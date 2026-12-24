/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/SslDevice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <crypto/pk.h>
#include <crypto/x509.h>
#include <lrc_hash.h>
#include <net/net_socket_ssl.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/RFile.h"
#include "Core/Config/MainSettings.h"
#include "Core/IOS/Network/IosSockets.h"
#include "Core/NetworkCapture.h"

enum
{
   SSL_NEW                       = 0x01,
   SSL_CONNECT                   = 0x02,
   SSL_SHUTDOWN                  = 0x06,
   SSL_SETCLIENTCERT             = 0x07,
   SSL_SETCLIENTCERTDEFAULT      = 0x08,
   SSL_REMOVECLIENTCERT          = 0x09,
   SSL_SETROOTCA                 = 0x0a,
   SSL_SETROOTCADEFAULT          = 0x0b,
   SSL_DOHANDSHAKEEX             = 0x0c,
   SSL_SETBUILTINROOTCA          = 0x0d,
   SSL_SETBUILTINCLIENTCERT      = 0x0e,
   SSL_DISABLEVERIFYOPTIONFORDEBUG = 0x0f,
   SSL_DEBUGGETVERSION           = 0x14,
   SSL_DEBUGGETTIME              = 0x15
};

#define MAX_CONNECTIONS 4
#define MAX_ROOT_CAS 4
#define ROOT_CA_STORE_SIZE 8192
#define CERT_STORE_SIZE 4096

/* A connection. Its certificates and key are DER, which the host's connection has lent from its
 * first handshake step until it is shut down. */
struct ios_ssl
{
   bool is_active;
   bool verifies;
   bool has_client_cert;
   void *tls; /* the host's, made at the first handshake step */
   int32_t fd;
   int32_t host;
   char hostname[256];
   uint32_t num_root_cas;
   uint32_t root_ca_size; /* of all of them */
   const unsigned char *root_cas[MAX_ROOT_CAS];
   size_t root_ca_sizes[MAX_ROOT_CAS];
   const unsigned char *client_cert;
   size_t client_cert_size;
   struct rsa_private_key key;
   uint8_t root_ca_store[ROOT_CA_STORE_SIZE];
   uint8_t client_cert_store[CERT_STORE_SIZE];
   uint8_t client_key_store[CERT_STORE_SIZE];
};

typedef struct ssl_device
{
   ios_device_t base;
   /* An alert about a certificate that is missing is only shown once */
   bool alerted;
} ssl_device_t;

static ios_ssl_t s_connections[MAX_CONNECTIONS];

/* Why the host's connection refused a certificate, which it tells through these */
static char s_verify_info[128];

void ssl_socket_log_verify_fail(int mode_required, const char *domain, const char *verify_info)
{
   (void)mode_required;
   snprintf(s_verify_info, sizeof(s_verify_info), "%s", verify_info ? verify_info : "");
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_SSL, __FILE__, __LINE__,
         "Certificate for %s refused: %s", domain ? domain : "", s_verify_info);
}

void ssl_socket_log_verify_disabled(const char *domain)
{
   (void)domain;
}

static int32_t verify_error(void)
{
   if (strstr(s_verify_info, "hostname"))
      return SSL_ERR_VCOMMONNAME;
   if (strstr(s_verify_info, "expired"))
      return SSL_ERR_VDATE;
   if (strstr(s_verify_info, "issuer") || strstr(s_verify_info, "trust"))
      return SSL_ERR_VROOTCA;
   return SSL_ERR_VCHAIN;
}

static void reset_connection(ios_ssl_t *ssl)
{
   /* The socket stays open: it is IosSockets.h's */
   if (ssl->tls)
      ssl_socket_free(ssl->tls);
   ssl->is_active        = false;
   ssl->tls              = NULL;
   ssl->fd               = -1;
   ssl->host             = -1;
   ssl->hostname[0]      = '\0';
   ssl->num_root_cas     = 0;
   ssl->root_ca_size     = 0;
   ssl->has_client_cert  = false;
   ssl->client_cert      = NULL;
   ssl->client_cert_size = 0;
}

ios_ssl_t *ios_ssl_find(uint32_t id)
{
   if (id < 1 || id > MAX_CONNECTIONS || !s_connections[id - 1].is_active)
      return NULL;
   return &s_connections[id - 1];
}

/* The connection's traffic */

static bool open_tls(ios_ssl_t *ssl)
{
   /* The suites IOS's servers have, RSA key exchange with CBC, after the ECDHE AEAD ones */
   static const unsigned suites[] = {
      0x1301, 0x1302, 0x1303, 0xc02f, 0xc030, 0xc02b, 0xc02c, 0xcca8, 0xcca9,
      0xc013, 0xc014, 0x009c, 0x009d, 0x003c, 0x003d, 0x002f, 0x0035
   };
   struct ssl_socket_retro_config config;

   memset(&config, 0, sizeof(config));
   /* The Wii sends no server_name; the host is still checked */
   config.flags = SSL_RETRO_NO_SNI;
   if (!ssl->verifies)
      config.flags |= SSL_RETRO_NO_VERIFY;
   config.trust       = ssl->root_cas;
   config.trust_lens  = ssl->root_ca_sizes;
   config.trust_count = ssl->num_root_cas;
   if (ssl->has_client_cert)
   {
      config.chain       = &ssl->client_cert;
      config.chain_lens  = &ssl->client_cert_size;
      config.chain_count = 1;
      config.key         = &ssl->key;
   }
   config.suites      = suites;
   config.suite_count = sizeof(suites) / sizeof(suites[0]);

   ssl->tls = ssl_socket_init(ssl->host, ssl->hostname);
   if (ssl->tls && ssl_socket_retro_configure(ssl->tls, &config) != 0)
   {
      ssl_socket_free(ssl->tls);
      ssl->tls = NULL;
   }
   return ssl->tls != NULL;
}

int32_t ios_ssl_handshake(ios_ssl_t *ssl)
{
   bool wants_read;
   bool wants_write;
   int result;

   if (!ssl->tls)
   {
      /* There is nothing the server could be checked against */
      if (ssl->verifies && !ssl->num_root_cas)
         return SSL_ERR_VROOTCA;
      if (!open_tls(ssl))
         return SSL_ERR_FAILED;
   }

   s_verify_info[0] = '\0';
   result           = ssl_socket_handshake_step(ssl->tls, &wants_read, &wants_write);
   if (result > 0)
      return SSL_OK;
   if (result == 0)
      return (wants_write && !wants_read) ? SSL_ERR_WAGAIN : SSL_ERR_RAGAIN;
   if (s_verify_info[0])
      return verify_error();
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_SSL, __FILE__, __LINE__,
         "Handshake with %s failed (%d)", ssl->hostname, ssl_socket_last_error(ssl->tls));
   return SSL_ERR_FAILED;
}

int32_t ios_ssl_write(ios_ssl_t *ssl, const uint8_t *data, uint32_t size)
{
   int32_t result;

   if (!ssl->tls)
      return SSL_ERR_FAILED;
   result = (int32_t)ssl_socket_send_all_nonblocking(ssl->tls, data, size, true);
   if (result < 0)
      return SSL_ERR_FAILED;
   if (result == 0)
      return size ? SSL_ERR_WAGAIN : SSL_ERR_ZERO;
   network_capture_ssl_write(data, (size_t)result, ssl->host);
   return result;
}

int32_t ios_ssl_read(ios_ssl_t *ssl, uint8_t *data, uint32_t size)
{
   bool error = false;
   int32_t result;

   /* What the last write left unsent goes first */
   if (!ssl->tls || ssl_socket_flush_nonblocking(ssl->tls) < 0)
      return SSL_ERR_FAILED;
   result = (int32_t)ssl_socket_receive_all_nonblocking(ssl->tls, &error, data, size);
   if (result > 0)
   {
      network_capture_ssl_read(data, (size_t)result, ssl->host);
      return result;
   }
   if (!error)
      return SSL_ERR_RAGAIN;
   /* The end of the stream is a read of 0 */
   return ssl_socket_last_error(ssl->tls) ? SSL_ERR_FAILED : SSL_ERR_ZERO;
}

/* Certificates */

static int base64_value(char c)
{
   if (c >= 'A' && c <= 'Z')
      return c - 'A';
   if (c >= 'a' && c <= 'z')
      return c - 'a' + 26;
   if (c >= '0' && c <= '9')
      return c - '0' + 52;
   if (c == '+')
      return 62;
   if (c == '/')
      return 63;
   return -1;
}

static bool is_pem(const uint8_t *data, size_t size)
{
   static const char begin[] = "-----BEGIN";
   return size >= sizeof(begin) - 1 && !memcmp(data, begin, sizeof(begin) - 1);
}

/* The DER of data's first PEM block, or data itself when it is not PEM, into out: its size, 0 when
 * it does not fit or is malformed */
static size_t to_der(const uint8_t *data, size_t size, uint8_t *out, size_t out_size)
{
   const char *p         = (const char*)data;
   const char *const end = p + size;
   size_t length         = 0;
   uint32_t bits         = 0;
   int num_bits          = 0;

   if (!is_pem(data, size))
   {
      if (size > out_size)
         return 0;
      memcpy(out, data, size);
      return size;
   }

   /* The base64 starts on the line after the BEGIN one */
   while (p < end && *p != '\n')
      p++;
   for (; p < end && *p != '-'; p++)
   {
      const int value = base64_value(*p);
      if (value < 0)
         continue;
      bits      = (bits << 6) | (uint32_t)value;
      num_bits += 6;
      if (num_bits >= 8)
      {
         num_bits -= 8;
         if (length == out_size)
            return 0;
         out[length++] = (uint8_t)(bits >> num_bits);
      }
   }
   return p < end ? length : 0;
}

/* False when it does not fit or is malformed */
static bool add_root_ca(ios_ssl_t *ssl, const uint8_t *data, size_t size)
{
   uint8_t *const der = ssl->root_ca_store + ssl->root_ca_size;
   size_t der_size;

   if (ssl->num_root_cas == MAX_ROOT_CAS)
      return false;
   der_size = to_der(data, size, der, ROOT_CA_STORE_SIZE - ssl->root_ca_size);
   if (!der_size)
      return false;
   ssl->root_cas[ssl->num_root_cas]      = der;
   ssl->root_ca_sizes[ssl->num_root_cas] = der_size;
   ssl->num_root_cas++;
   ssl->root_ca_size += (uint32_t)der_size;
   return true;
}

/* One that is dumped from a console, off the NAND's directory. The loan is to be ended either
 * way. */
static bool load_dump(ssl_device_t *device, rfile_loan_t *loan, const char *name,
      const uint8_t *expected_hash)
{
   char path[PATH_MAX_LENGTH];
   uint8_t hash[32];
   const char *problem = NULL;

   snprintf(path, sizeof(path), "%s/%s", common_file_user_path(D_SESSION_WIIROOT_IDX), name);
   if (!rfile_loan_begin(loan, path))
   {
      problem = "could not be read";
   }
   else
   {
      struct sha256_state sha;
      sha256_stream_init(&sha, 0);
      sha256_stream_update(&sha, loan->data, (size_t)loan->size);
      sha256_stream_final(&sha, hash);
      if (!memcmp(hash, expected_hash, sizeof(hash)))
         return true;
      problem = "is invalid";
   }

   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_SSL, __FILE__, __LINE__, "%s %s", path, problem);
   if (!device->alerted)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "IOS: A file required for SSL services (%s) %s. Please refer to "
            "https://dolphin-emu.org/docs/guides/wii-network-guide/ for "
            "instructions on setting up Wii networking.", path, problem);
   return false;
}

static int32_t set_builtin_root_ca(ssl_device_t *device, ios_ssl_t *ssl)
{
   static const uint8_t hash[32] = {
      0xc5, 0xb0, 0xf8, 0xdf, 0xce, 0xc6, 0xb9, 0xed, 0x2a, 0xc3, 0x8b, 0x8b, 0xc6, 0x9a, 0x4d,
      0xb7, 0xc2, 0x09, 0xdc, 0x17, 0x7d, 0x24, 0x3c, 0x8d, 0xf2, 0xbd, 0xdf, 0x9e, 0x39, 0x17,
      0x1e, 0x5f
   };
   rfile_loan_t root_ca;
   bool added = false;

   if (load_dump(device, &root_ca, "rootca.pem", hash))
      added = add_root_ca(ssl, root_ca.data, (size_t)root_ca.size);
   else
      device->alerted = true;
   rfile_loan_end(&root_ca);
   return added ? SSL_OK : SSL_ERR_FAILED;
}

static int32_t set_builtin_client_cert(ssl_device_t *device, ios_ssl_t *ssl)
{
   static const uint8_t cert_hash[32] = {
      0x22, 0x9e, 0xc6, 0x78, 0x52, 0x5e, 0x06, 0x05, 0x88, 0xe8, 0xea, 0x23, 0xe5, 0x45, 0x9e,
      0xc1, 0x4a, 0xf3, 0xc2, 0xeb, 0xb7, 0xb9, 0xe6, 0x9e, 0xc4, 0x6b, 0x0f, 0xaf, 0x01, 0x17,
      0x30, 0xd9
   };
   static const uint8_t key_hash[32] = {
      0x72, 0x3b, 0xe9, 0xb3, 0x2c, 0x3a, 0xfb, 0x83, 0xa4, 0xa3, 0x75, 0x7a, 0xdf, 0x35, 0x25,
      0x29, 0xe9, 0x0c, 0x0a, 0xd6, 0xfa, 0xd5, 0x25, 0x09, 0x96, 0x3b, 0xa8, 0x94, 0x2a, 0xe6,
      0x25, 0xdf
   };
   rfile_loan_t cert;
   rfile_loan_t key;
   const bool has_cert = load_dump(device, &cert, "clientca.pem", cert_hash);
   const bool has_key  = load_dump(device, &key, "clientcakey.pem", key_hash);
   size_t cert_size    = 0;
   size_t key_size     = 0;

   if (has_cert && has_key)
   {
      cert_size = to_der(cert.data, (size_t)cert.size, ssl->client_cert_store,
            sizeof(ssl->client_cert_store));
      key_size  = to_der(key.data, (size_t)key.size, ssl->client_key_store,
            sizeof(ssl->client_key_store));
   }
   else
   {
      device->alerted = true;
   }
   rfile_loan_end(&cert);
   rfile_loan_end(&key);

   /* The key points into what it is made of */
   ssl->has_client_cert = cert_size && key_size
         && x509_rsa_private_key_parse(&ssl->key, ssl->client_key_store, key_size) == 0;
   ssl->client_cert      = ssl->has_client_cert ? ssl->client_cert_store : NULL;
   ssl->client_cert_size = ssl->has_client_cert ? cert_size : 0;
   return ssl->has_client_cert ? SSL_OK : SSL_ERR_FAILED;
}

/* One the title has itself, as DER */
static int32_t set_root_ca(const memory_manager_t *memory, ios_ssl_t *ssl,
      const mem_buffer_t *buffer)
{
   const uint8_t *const der = mem_get_pointer_for_range(memory, buffer->address, buffer->size);

   if (der && config_get_bool(&MAIN_NETWORK_SSL_DUMP_ROOT_CA))
   {
      char path[PATH_MAX_LENGTH];
      snprintf(path, sizeof(path), "%s%s_rootca.der", common_file_user_path(D_DUMPSSL_IDX),
            ssl->hostname);
      filestream_write_file(path, der, buffer->size);
   }
   return der && buffer->size && !is_pem(der, buffer->size) && add_root_ca(ssl, der, buffer->size)
         ? SSL_OK : SSL_ERR_FAILED;
}

/* The device */

/* Its ID, or how it failed */
static int32_t new_connection(const memory_manager_t *memory, const ios_ioctlv_request_t *request)
{
   const mem_buffer_t *const name = &request->io_vectors[1];
   const bool verifies = mem_read_u32(memory, request->io_vectors[0].address) != 0;
   int32_t i;

   for (i = 0; i < MAX_CONNECTIONS; i++)
   {
      ios_ssl_t *const ssl = &s_connections[i];
      size_t length        = 0;

      if (ssl->is_active)
         continue;
      reset_connection(ssl);
      /* Terminated, or as long as the buffer when that is not empty */
      while (length < sizeof(ssl->hostname) && (!name->size || length < name->size))
      {
         ssl->hostname[length] =
               (char)mem_read_u8(memory, name->address + (uint32_t)length);
         if (!ssl->hostname[length])
            break;
         length++;
      }
      if (length == sizeof(ssl->hostname))
      {
         ssl->hostname[0] = '\0';
         return SSL_ERR_FAILED;
      }
      ssl->hostname[length] = '\0';
      ssl->verifies  = config_get_bool(&MAIN_NETWORK_SSL_VERIFY_CERTIFICATES) && verifies;
      ssl->is_active = true;
      common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_SSL, __FILE__, __LINE__,
            "IOCTLV_NET_SSL_NEW (%d, %s) = %d", verifies, ssl->hostname, (int)(i + 1));
      return i + 1;
   }
   return SSL_ERR_FAILED;
}

static int32_t run_command(ssl_device_t *device, ios_ssl_t *ssl,
      const ios_ioctlv_request_t *request)
{
   ios_kernel_t *const kernel       = device->base.kernel;
   const mem_buffer_t *const buffer = &request->io_vectors[1];

   if (!ssl)
      return SSL_ERR_ID;
   switch (request->request)
   {
      case SSL_CONNECT:
         ssl->fd   = (int32_t)mem_read_u32(kernel->memory, buffer->address);
         ssl->host = ios_socket_host(kernel->sockets, ssl->fd);
         break;
      case SSL_SHUTDOWN:
         reset_connection(ssl);
         break;
      case SSL_REMOVECLIENTCERT:
         ssl->has_client_cert  = false;
         ssl->client_cert      = NULL;
         ssl->client_cert_size = 0;
         break;
      case SSL_SETROOTCA:
         return set_root_ca(kernel->memory, ssl, buffer);
      case SSL_SETBUILTINROOTCA:
         return set_builtin_root_ca(device, ssl);
      case SSL_SETBUILTINCLIENTCERT:
         return set_builtin_client_cert(device, ssl);
      default:
         /* The default certificates */
         break;
   }
   return SSL_OK;
}

static ios_reply_t ssl_device_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   ios_kernel_t *const kernel     = device->kernel;
   memory_manager_t *const memory = kernel->memory;
   ios_ssl_t *ssl;
   int32_t result;

   switch (request->request)
   {
      case SSL_NEW:
         result = new_connection(memory, request);
         break;

      case IOS_SSL_DOHANDSHAKE:
      case IOS_SSL_READ:
      case IOS_SSL_WRITE:
         ssl = ios_ssl_find(mem_read_u32(memory, request->io_vectors[0].address));
         if (ssl)
         {
            ios_socket_queue(kernel->sockets, ssl->fd, &request->base, true, request->request);
            return ios_reply_none();
         }
         result = SSL_ERR_ID;
         break;

      case SSL_CONNECT:
      case SSL_SHUTDOWN:
      case SSL_SETCLIENTCERTDEFAULT:
      case SSL_REMOVECLIENTCERT:
      case SSL_SETROOTCA:
      case SSL_SETROOTCADEFAULT:
      case SSL_SETBUILTINROOTCA:
      case SSL_SETBUILTINCLIENTCERT:
         ssl    = ios_ssl_find(mem_read_u32(memory, request->io_vectors[0].address));
         result = run_command((ssl_device_t*)device, ssl, request);
         break;

      default:
         ios_ioctlv_dump_unknown(request, memory, device->name, COMMON_LOG_IOS_SSL,
               COMMON_LOG_LERROR);
         return ios_reply(IPC_SUCCESS);
   }

   mem_write_u32(memory, (uint32_t)result, request->in_vectors[0].address);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_SSL, __FILE__, __LINE__,
         "Command %#x = %d, In: (%08x, %u) (%08x, %u), Out: (%08x, %u) (%08x, %u)",
         (unsigned)request->request, (int)result, (unsigned)request->in_vectors[0].address,
         (unsigned)request->in_vectors[0].size, (unsigned)request->in_vectors[1].address,
         (unsigned)request->in_vectors[1].size, (unsigned)request->io_vectors[0].address,
         (unsigned)request->io_vectors[0].size, (unsigned)request->io_vectors[1].address,
         (unsigned)request->io_vectors[1].size);
   return ios_reply(IPC_SUCCESS);
}

static ios_reply_t ssl_device_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   ios_ioctl_log(request, device->name, COMMON_LOG_IOS_SSL, COMMON_LOG_LINFO);
   return ios_reply(IPC_SUCCESS);
}

static void reset_connections(void)
{
   uint32_t i;
   for (i = 0; i < MAX_CONNECTIONS; i++)
      reset_connection(&s_connections[i]);
}

static void ssl_device_destroy(ios_device_t *device)
{
   reset_connections();
   free(device);
}

ios_device_t *ios_ssl_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      ssl_device_destroy, NULL, NULL, NULL, NULL, NULL, NULL, ssl_device_ioctl, ssl_device_ioctlv,
      NULL, false
   };
   ssl_device_t *const device = (ssl_device_t*)malloc(sizeof(*device));

   if (!device)
      return NULL;
   ios_device_init(&device->base, &ops, kernel, "/dev/net/ssl", IOS_DEVICE_STATIC);
   device->alerted = false;
   reset_connections();
   return &device->base;
}

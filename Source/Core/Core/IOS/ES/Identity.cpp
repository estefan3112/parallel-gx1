// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/ES/ES.h"

#include <cstring>
#include <utility>

#include <lrc_hash.h>

#include "Common/Logging/Log.h"
#include "Common/StringUtil.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/IOS/IOSC.h"
#include "Core/IOS/Uids.h"
#include "Core/System.h"

namespace IOS::HLE
{
ReturnCode ESCore::GetDeviceId(u32* device_id) const
{
  *device_id = iosc_device_id(m_ios.GetIOSC());
  INFO_LOG(IOS_ES, "GetDeviceId: %08X", *device_id);
  return IPC_SUCCESS;
}

IPCReply ESDevice::GetDeviceId(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(0, 1) || request.io_vectors[0].size != sizeof(u32))
    return IPCReply(ES_EINVAL);

  u32 device_id;
  const ReturnCode ret = m_core.GetDeviceId(&device_id);
  if (ret != IPC_SUCCESS)
    return IPCReply(ret);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  mem_write_u32(&memory, device_id, request.io_vectors[0].address);
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::Encrypt(u32 uid, const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(3, 2))
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  u32 keyIndex = mem_read_u32(&memory, request.in_vectors[0].address);
  u32 size = request.in_vectors[2].size;
  u8* source = mem_get_pointer_for_range(&memory, request.in_vectors[2].address, size);
  u8* iv = mem_get_pointer_for_range(&memory, request.io_vectors[0].address, 16);
  u8* destination = mem_get_pointer_for_range(&memory, request.io_vectors[1].address, size);
  // every buffer in emulated memory, or nothing is done
  if (!iv || ((!source || !destination) && size != 0))
    return IPCReply(ES_EINVAL);

  // TODO: Check whether the active title is allowed to encrypt.

  const ReturnCode ret =
      iosc_encrypt(GetEmulationKernel().GetIOSC(), keyIndex, iv, source, size, destination, PID_ES);
  return IPCReply(ret);
}

IPCReply ESDevice::Decrypt(u32 uid, const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(3, 2))
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  u32 keyIndex = mem_read_u32(&memory, request.in_vectors[0].address);
  u32 size = request.in_vectors[2].size;
  u8* source = mem_get_pointer_for_range(&memory, request.in_vectors[2].address, size);
  u8* iv = mem_get_pointer_for_range(&memory, request.io_vectors[0].address, 16);
  u8* destination = mem_get_pointer_for_range(&memory, request.io_vectors[1].address, size);
  // every buffer in emulated memory, or nothing is done
  if (!iv || ((!source || !destination) && size != 0))
    return IPCReply(ES_EINVAL);

  // TODO: Check whether the active title is allowed to decrypt.

  const ReturnCode ret =
      iosc_decrypt(GetEmulationKernel().GetIOSC(), keyIndex, iv, source, size, destination, PID_ES);
  return IPCReply(ret);
}

IPCReply ESDevice::CheckKoreaRegion(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(0, 0))
    return IPCReply(ES_EINVAL);

  // note by DacoTaco : name is unknown, I just tried to name it SOMETHING.
  // IOS70 has this to let system menu 4.2 check if the console is region changed. it returns
  // -1017
  // if the IOS didn't find the Korean keys and 0 if it does. 0 leads to a error 003
  INFO_LOG(IOS_ES, "IOCTL_ES_CHECKKOREAREGION: Title checked for Korean keys.");
  return IPCReply(ES_EINVAL);
}

IPCReply ESDevice::GetDeviceCertificate(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(0, 1) || request.io_vectors[0].size != 0x180)
    return IPCReply(ES_EINVAL);

  INFO_LOG(IOS_ES, "IOCTL_ES_GETDEVICECERT");

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  u8 cert[sizeof(es_cert_ecc_t)];
  iosc_device_certificate(GetEmulationKernel().GetIOSC(), cert);
  mem_copy_to_emu(&memory, request.io_vectors[0].address, cert, sizeof(cert));
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::Sign(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(1, 2))
    return IPCReply(ES_EINVAL);

  INFO_LOG(IOS_ES, "IOCTL_ES_SIGN");
  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  u8* ap_cert_out =
      mem_get_pointer_for_range(&memory, request.io_vectors[1].address, sizeof(es_cert_ecc_t));
  u32 data_size = request.in_vectors[0].size;
  u8* data = mem_get_pointer_for_range(&memory, request.in_vectors[0].address, data_size);
  u8* sig_out = mem_get_pointer_for_range(&memory, request.io_vectors[0].address, 60);

  if (!m_core.m_title_context.active)
    return IPCReply(ES_EINVAL);
  // every buffer in emulated memory, or nothing is signed
  if (!ap_cert_out || !sig_out || (!data && data_size != 0))
    return IPCReply(ES_EINVAL);

  iosc_sign(GetEmulationKernel().GetIOSC(), sig_out, ap_cert_out,
            m_core.m_title_context.tmd.GetTitleId(), data, data_size);
  return IPCReply(IPC_SUCCESS);
}

ReturnCode ESCore::VerifySign(const u8* hash, size_t hash_size, const u8* ecc_signature,
                              const u8* certs_bytes, size_t certs_size)
{
  // The AP certificate is the one whose name, longer than "AP", sorts first
  bool any_cert = false;
  bool found_ap = false;
  size_t ap_offset = 0;
  char ap_name[ES_CERT_NAME_SIZE];
  size_t processed = 0;
  size_t cert_size;
  char cert_name[ES_CERT_NAME_SIZE];
  while (es_cert_chain_read(certs_bytes, certs_size, processed, &cert_size, cert_name))
  {
    any_cert = true;
    if (std::strlen(cert_name) > 2 && !std::strncmp(cert_name, "AP", 2) &&
        (!found_ap || std::strcmp(cert_name, ap_name) < 0))
    {
      found_ap = true;
      ap_offset = processed;
      std::memcpy(ap_name, cert_name, sizeof(ap_name));
    }
    processed += cert_size;
  }
  if (!any_cert)
    return ES_EINVAL;
  if (!found_ap)
    return ES_UNKNOWN_ISSUER;
  const u8* const ap = certs_bytes + ap_offset;

  // The last of the issuers, which '-' separates, when there is more than one
  char ap_issuer[ES_ISSUER_SIZE];
  es_signature_issuer(ap, ap_issuer);
  const char* piece = nullptr;
  size_t piece_length = 0;
  size_t split_pos = 0;
  size_t ap_issuer_count = 0;
  while (common_string_split_next(ap_issuer, std::strlen(ap_issuer), '-', &split_pos, &piece,
                                  &piece_length))
  {
    ap_issuer_count++;
  }
  const std::string ng_name(piece ? piece : "", piece_length);
  size_t ng_offset;
  if (ap_issuer_count <= 1 ||
      !es_cert_chain_find(certs_bytes, certs_size, ng_name.c_str(), &ng_offset))
  {
    return ES_UNKNOWN_ISSUER;
  }
  const u8* const ng = certs_bytes + ng_offset;

  iosc_t* const iosc = m_ios.GetIOSC();
  u32 ng_cert;
  ReturnCode ret =
      iosc_create_object(iosc, &ng_cert, IOSC_TYPE_PUBLIC_KEY, IOSC_SUBTYPE_ECC233, PID_ES);
  if (ret != IPC_SUCCESS)
    return ret;

  // Both handles are deleted on the way out.
  u32 ap_cert;
  bool have_ap_cert = false;
  do
  {
    ret =
        VerifyContainer(VerifyContainerType::Device, VerifyMode::DoNotUpdateCertStore, ng,
                        es_cert_size(ng, certs_size - ng_offset), certs_bytes, certs_size, ng_cert);
    if (ret != IPC_SUCCESS)
    {
      ERROR_LOG(IOS_ES, "VerifySign: VerifyContainer(ng) failed with error %d",
                std::to_underlying(ret));
      break;
    }

    size_t ap_signature_size;
    const u8* const ap_signature = es_signature_bytes(ap, &ap_signature_size);
    u8 ap_sha1[20];
    es_signed_sha1(ap, es_cert_size(ap, certs_size - ap_offset), ap_sha1);
    ret = iosc_verify(iosc, ap_sha1, ng_cert, ap_signature, ap_signature_size, PID_ES);
    if (ret != IPC_SUCCESS)
    {
      ERROR_LOG(IOS_ES, "VerifySign: IOSC_VerifyPublicKeySign(ap) failed with error %d",
                std::to_underlying(ret));
      break;
    }

    ret = iosc_create_object(iosc, &ap_cert, IOSC_TYPE_PUBLIC_KEY, IOSC_SUBTYPE_ECC233, PID_ES);
    if (ret != IPC_SUCCESS)
      break;
    have_ap_cert = true;

    size_t ap_key_size;
    ret = iosc_import_public_key(iosc, ap_cert, es_cert_public_key(ap, &ap_key_size), nullptr,
                                 PID_ES);
    if (ret != IPC_SUCCESS)
    {
      ERROR_LOG(IOS_ES, "VerifySign: IOSC_ImportPublicKey(ap) failed with error %d",
                std::to_underlying(ret));
      break;
    }

    u8 hash_digest[20];
    SHA1Digest(hash, hash_size, hash_digest);
    ret = iosc_verify(iosc, hash_digest, ap_cert, ecc_signature, 60, PID_ES);
    if (ret != IPC_SUCCESS)
    {
      ERROR_LOG(IOS_ES, "VerifySign: IOSC_VerifyPublicKeySign(data) failed with error %d",
                std::to_underlying(ret));
      break;
    }

    INFO_LOG(IOS_ES, "VerifySign: all checks passed");
  } while (0);

  if (have_ap_cert)
    iosc_delete_object(iosc, ap_cert, PID_ES);
  iosc_delete_object(iosc, ng_cert, PID_ES);
  return ret;
}

IPCReply ESDevice::VerifySign(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(3, 0))
    return IPCReply(ES_EINVAL);
  if (request.in_vectors[1].size != 60)
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  // all three read where they lie in guest memory
  const u8* const hash =
      mem_get_pointer_for_range(&memory, request.in_vectors[0].address, request.in_vectors[0].size);
  const u8* const ecc_signature =
      mem_get_pointer_for_range(&memory, request.in_vectors[1].address, request.in_vectors[1].size);
  const u8* const certs =
      mem_get_pointer_for_range(&memory, request.in_vectors[2].address, request.in_vectors[2].size);
  if ((!hash && request.in_vectors[0].size) || !ecc_signature ||
      (!certs && request.in_vectors[2].size))
  {
    return IPCReply(ES_EINVAL);
  }

  return IPCReply(m_core.VerifySign(hash, request.in_vectors[0].size, ecc_signature, certs,
                                    request.in_vectors[2].size));
}
}  // namespace IOS::HLE

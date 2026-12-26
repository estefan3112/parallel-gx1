/* WFS, the file system of titles that install to a USB drive, and what installs
 * them: wfs.sh builds this with Core/IOS/WFS and runs it. The requests are what
 * a title would make, with made-up files, archives, TMDs and patches; what comes
 * of them is looked for on the host and in the console's memory.
 *
 *    wfs <directory> [rounds] [seed] [any fourth argument: print the digest] */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#include <boolean.h>
#include <crypto/crypto.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/Swap.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/ES/EsFormats.h"
#include "Core/IOS/FS/FsCore.h"
#include "Core/IOS/FS/NandFs.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/WFS/WFSI.h"
#include "Core/IOS/WFS/WFSSRV.h"

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* where the requests have things */
#define RAM_SIZE  0x100000u
#define AT_IN     0x1000u
#define AT_OUT    0x2000u
#define AT_DATA   0x10000u

static u8 s_ram[RAM_SIZE];
static struct memory_manager s_memory;
static struct ios_kernel s_kernel;
static ios_device_t *s_wfssrv, *s_wfsi;
static unsigned s_num_replies;
static u8 s_common_key[16];
static u8 s_title_key[16];
static es_ticket_t s_ticket;
static bool s_has_ticket;
static u8 s_tmd[sizeof(es_tmd_header_t) + 4 * sizeof(es_content_t)];
static bool s_is_installed;

static int s_failures;
static u32 s_digest;
static const char *s_test = "";

static void fail(const char *what, u32 where)
{
   if (s_failures++ < 20)
      printf("%s: %s (%lx)\n", s_test, what, (unsigned long)where);
}

static void note(u32 v)
{
   s_digest = (s_digest ^ v) * 0x01000193;
   s_digest ^= s_digest >> 15;
}

static void note_bytes(const u8 *data, size_t size)
{
   size_t i;
   for (i = 0; i < size; i++)
      note(data[i]);
}

/* ---- Made-up numbers. No expression takes more than one: their order would be the compiler's. */

static u32 s_seed;

static u32 any(void)
{
   s_seed ^= s_seed << 13;
   s_seed ^= s_seed >> 17;
   s_seed ^= s_seed << 5;
   return s_seed;
}

static u32 below(u32 n)
{
   return (any() >> 7) % n;
}

static void any_bytes(void *data, size_t size)
{
   size_t i;
   for (i = 0; i < size; i++)
      ((u8*)data)[i] = (u8)(any() >> 11);
}

/* ---- What the devices call */

const uint8_t *iosc_common_key(bool is_devkit, unsigned index)
{
   (void)is_devkit;
   return index == 0 ? s_common_key : NULL;
}

void iosc_decrypt_shared(const iosc_t *iosc, const uint8_t *public_key, uint8_t *iv,
      uint8_t *key)
{
   (void)iosc;
   (void)public_key;
   (void)iv;
   (void)key;
}

int common_cpu_has_crc32(void)
{
   return 0;
}

int common_cpu_has_crc_fold(void)
{
   return 0;
}

bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   (void)yes_no;
   (void)style;
   (void)log_type;
   (void)file;
   (void)line;
   (void)format;
   return true;
}

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   (void)file;
   (void)line;
   (void)format;
}

void pointer_wrap_do(pointer_wrap_t *p, void *data, uint32_t size)
{
   (void)p;
   (void)data;
   (void)size;
}

/* What the same files have for the NAND, never called here */

nand_fs_result_t nand_fs_create_and_open(nand_fs_t *fs, uint32_t uid, uint16_t gid,
      const char *path, nand_fs_modes_t modes, uint32_t *fd)
{
   (void)fs;
   (void)uid;
   (void)gid;
   (void)path;
   (void)modes;
   (void)fd;
   return NAND_FS_INVALID;
}

nand_fs_result_t nand_fs_close(nand_fs_t *fs, uint32_t fd)
{
   (void)fs;
   (void)fd;
   return NAND_FS_INVALID;
}

nand_fs_result_t nand_fs_write(nand_fs_t *fs, uint32_t fd, const void *data, uint32_t size,
      uint32_t *bytes_written)
{
   (void)fs;
   (void)fd;
   (void)data;
   (void)size;
   (void)bytes_written;
   return NAND_FS_INVALID;
}

nand_fs_result_t nand_fs_seek(nand_fs_t *fs, uint32_t fd, uint32_t offset, uint32_t whence,
      uint32_t *new_offset)
{
   (void)fs;
   (void)fd;
   (void)offset;
   (void)whence;
   (void)new_offset;
   return NAND_FS_INVALID;
}

nand_fs_result_t nand_fs_rename(nand_fs_t *fs, uint32_t uid, uint16_t gid, const char *old_path,
      const char *new_path)
{
   (void)fs;
   (void)uid;
   (void)gid;
   (void)old_path;
   (void)new_path;
   return NAND_FS_INVALID;
}

int64_t fs_core_open(fs_core_t *core, uint32_t uid, uint16_t gid, const char *path, uint8_t mode,
      uint64_t *ticks)
{
   (void)core;
   (void)uid;
   (void)gid;
   (void)path;
   (void)mode;
   (void)ticks;
   return -1;
}

int32_t fs_core_close(fs_core_t *core, uint64_t fd, uint64_t *ticks)
{
   (void)core;
   (void)fd;
   (void)ticks;
   return -1;
}

int32_t fs_core_read(fs_core_t *core, uint64_t fd, void *data, uint32_t size, uint64_t *ticks)
{
   (void)core;
   (void)fd;
   (void)data;
   (void)size;
   (void)ticks;
   return -1;
}

disc_region_t disc_region_of_sys_menu(uint16_t title_version)
{
   (void)title_version;
   return DISC_REGION_NTSC_U;
}

static bool is_ram(u32 address, size_t size)
{
   return address <= RAM_SIZE && size <= RAM_SIZE - address;
}

uint8_t *mem_get_pointer_for_range(const memory_manager_t *mem, uint32_t address, size_t size)
{
   (void)mem;
   return is_ram(address, size) ? s_ram + address : NULL;
}

void mem_copy_from_emu(const memory_manager_t *mem, void *data, uint32_t address, size_t size)
{
   (void)mem;
   if (is_ram(address, size))
      memcpy(data, s_ram + address, size);
   else
      fail("a read outside the memory", address);
}

void mem_copy_string_from_emu(const memory_manager_t *mem, char *out, uint32_t address,
      size_t size)
{
   out[0] = '\0';
   mem_copy_from_emu(mem, out, address, size);
   out[size] = '\0';
}

void mem_copy_to_emu(memory_manager_t *mem, uint32_t address, const void *data, size_t size)
{
   (void)mem;
   if (is_ram(address, size))
      memcpy(s_ram + address, data, size);
   else
      fail("a write outside the memory", address);
}

void mem_memset(memory_manager_t *mem, uint32_t address, uint8_t value, size_t size)
{
   (void)mem;
   if (is_ram(address, size))
      memset(s_ram + address, value, size);
}

uint8_t mem_read_u8(const memory_manager_t *mem, uint32_t address)
{
   (void)mem;
   return is_ram(address, 1) ? s_ram[address] : 0;
}

uint16_t mem_read_u16(const memory_manager_t *mem, uint32_t address)
{
   (void)mem;
   return common_read_be16(s_ram + address);
}

uint32_t mem_read_u32(const memory_manager_t *mem, uint32_t address)
{
   (void)mem;
   return common_read_be32(s_ram + address);
}

uint64_t mem_read_u64(const memory_manager_t *mem, uint32_t address)
{
   (void)mem;
   return (uint64_t)common_read_be32(s_ram + address) << 32
      | common_read_be32(s_ram + address + 4);
}

void mem_write_u8(memory_manager_t *mem, uint8_t var, uint32_t address)
{
   (void)mem;
   s_ram[address] = var;
}

void mem_write_u16(memory_manager_t *mem, uint16_t var, uint32_t address)
{
   (void)mem;
   common_write_be16(s_ram + address, var);
}

void mem_write_u32(memory_manager_t *mem, uint32_t var, uint32_t address)
{
   (void)mem;
   common_write_be32(s_ram + address, var);
}

void mem_write_u64(memory_manager_t *mem, uint64_t var, uint32_t address)
{
   mem_write_u32(mem, (uint32_t)(var >> 32), address);
   mem_write_u32(mem, (uint32_t)var, address + 4);
}

void ios_device_init(ios_device_t *device, const ios_device_ops_t *ops, ios_kernel_t *kernel,
      const char *name, uint32_t type)
{
   device->ops       = ops;
   device->kernel    = kernel;
   device->type      = type;
   device->is_active = false;
   snprintf(device->name, sizeof(device->name), "%s", name);
}

ios_device_t *ios_kernel_find_device(const ios_kernel_t *ios, const char *name)
{
   (void)ios;
   return !strcmp(name, "/dev/usb/wfssrv") ? s_wfssrv : NULL;
}

/* The hanging ones: at an address of their own, with their output there too */
ios_ioctl_request_t ios_ioctl_request_at(const memory_manager_t *memory, uint32_t address)
{
   ios_ioctl_request_t request;
   (void)memory;
   memset(&request, 0, sizeof(request));
   request.base.address = address;
   request.buffer_out   = address + 0x20;
   return request;
}

void ios_kernel_reply(ios_kernel_t *ios, const ios_request_t *request, int32_t value)
{
   (void)ios;
   if (value != 0 || common_read_be32(s_ram + request->address + 0x20) != 0x80000000u)
      fail("a hanging request is not told of the end", request->address);
   s_num_replies++;
}

void ios_ioctl_dump_unknown(const ios_ioctl_request_t *request, const memory_manager_t *memory,
      const char *device, int type, int level)
{
   (void)memory;
   (void)device;
   (void)type;
   (void)level;
   note(request->request);
}

uint64_t es_active_title_id(const es_core_t *es)
{
   (void)es;
   return common_read_be64(s_tmd + offsetof(es_tmd_header_t, title_id));
}

void es_find_tmd(const es_core_t *es, uint64_t title_id, es_blob_t *tmd, uint64_t *ticks)
{
   (void)es;
   (void)title_id;
   (void)ticks;
   if (s_is_installed)
      es_blob_set(tmd, s_tmd, sizeof(s_tmd));
}

void es_find_ticket(const es_core_t *es, uint64_t title_id, int version, es_blob_t *ticket)
{
   (void)es;
   if (title_id != es_active_title_id(es) || version != ES_ANY_TICKET_VERSION)
      fail("another title's ticket is looked for", (u32)title_id);
   if (s_has_ticket)
      es_blob_set(ticket, (const u8*)&s_ticket, sizeof(s_ticket));
}

/* ---- Requests */

static int32_t call(ios_device_t *device, u32 number, u32 out_size)
{
   ios_ioctl_request_t request;
   ios_reply_t reply;
   memset(&request, 0, sizeof(request));
   request.base.address    = 0x800;
   request.request         = number;
   request.buffer_in       = AT_IN;
   request.buffer_in_size  = 0x400;
   request.buffer_out      = AT_OUT;
   request.buffer_out_size = out_size;
   memset(s_ram + AT_OUT, 0xcc, 0x100);
   reply = device->ops->ioctl(device, &request);
   if (!reply.has_reply)
      fail("no reply", number);
   note(number);
   note((u32)reply.return_value);
   note_bytes(s_ram + AT_OUT, 0x40);
   return reply.return_value;
}

static void in32(u32 offset, u32 value)
{
   common_write_be32(s_ram + AT_IN + offset, value);
}

static void in16(u32 offset, u32 value)
{
   common_write_be16(s_ram + AT_IN + offset, (u16)value);
}

static u32 out32(u32 offset)
{
   return common_read_be32(s_ram + AT_OUT + offset);
}

static void in_path(u32 offset, const char *path)
{
   const size_t length = strlen(path);
   in16(offset, (u32)length);
   memcpy(s_ram + AT_IN + offset + 2, path, length);
}

/* ---- Files */

#define NAMES 6
#define MAX_FILE 300

typedef struct model_file
{
   bool exists;
   u32 size;
   u32 num_open;
   bool is_written; /* by the one descriptor it then has */
   u8 data[MAX_FILE];
} model_file_t;

typedef struct model_fd
{
   int file; /* -1 when it is free */
   u32 mode;
   u32 position;
} model_fd_t;

/* One of the ways to write the name of a file of /vol/msc01/test */
static void make_name(char *out, u32 file)
{
   static const char *const forms[] = {
      "/vol/msc01/test/f%u", "f%u", "./f%u", "~/f%u", "/vol//msc01/./test/f%u/",
      "/vol/msc01/x/../test/f%u", "../test/f%u", "~/../test/f%u" };
   sprintf(out, forms[below(COUNT(forms))], (unsigned)file);
}

static int32_t open_file(u32 file, u32 mode, u32 *fd)
{
   char name[64];
   const bool create = mode == 2 && below(2);
   int32_t result;
   make_name(name, file);
   in32(0, mode);
   in_path(0x20, name);
   result = call(s_wfssrv, create ? 0x19 : 0x1A, 0x20);
   *fd    = common_read_be16(s_ram + AT_OUT + (create ? 0 : 0x14));
   return result;
}

static void close_file(u32 fd)
{
   in16(4, fd);
   if (call(s_wfssrv, below(2) ? 0x1E : 0x47, 0) != 0)
      fail("close", fd);
}

static void check_transfer(model_file_t *file, model_fd_t *open_fd, u32 fd)
{
   const bool absolute = below(2) != 0;
   const bool write    = open_fd->mode == 2 || (open_fd->mode == 3 && below(2));
   const u32 position  = absolute ? below(file->size + 1) : open_fd->position;
   u32 size            = below(60);
   int32_t result;

   if (write && size > MAX_FILE - position)
      size = MAX_FILE - position;
   in32(0, AT_DATA);
   in32(4, absolute ? position : any());
   in32(8, size);
   in16(0xC, fd);
   any_bytes(s_ram + AT_DATA, size);
   if (write)
   {
      memcpy(file->data + position, s_ram + AT_DATA, size);
      if (position + size > file->size)
         file->size = position + size;
      result = call(s_wfssrv, absolute ? 0x49 : 0x22, 0);
      if (result != 0)
         fail("write", (u32)result);
   }
   else
   {
      const u32 left = file->size - position;
      if (size > left)
         size = left;
      result = call(s_wfssrv, absolute ? 0x48 : 0x20, 0);
      if (result != (int32_t)size || memcmp(s_ram + AT_DATA, file->data + position, size))
         fail("read", (u32)result);
   }
   if (!absolute)
      open_fd->position += size;
}

static void test_files(void)
{
   model_file_t files[NAMES];
   model_fd_t fds[8];
   u32 i, step;
   char name[64];

   s_test = "files";
   memset(files, 0, sizeof(files));
   for (i = 0; i < COUNT(fds); i++)
      fds[i].file = -1;
   in_path(32, "/vol");
   call(s_wfssrv, 0x0c, 0);
   in_path(32, "/vol/msc01");
   call(s_wfssrv, 0x0c, 0);
   in_path(32, "/vol/msc01/test");
   if (call(s_wfssrv, 0x0c, 0) != 0 || call(s_wfssrv, 0x0c, 0) != WFS_EEXIST)
      fail("mkdir", 0);
   in_path(0, "/vol/msc01/test");
   call(s_wfssrv, 0x10, 0);
   call(s_wfssrv, 0x11, 0);
   if (call(s_wfssrv, 0x12, 0) != 0 || common_read_be16(s_ram + AT_OUT) != 15
         || memcmp(s_ram + AT_OUT + 2, "/vol/msc01/test", 15))
      fail("home", 0);

   for (step = 0; step < 400; step++)
   {
      const u32 n         = below(NAMES);
      const u32 fd        = below(COUNT(fds));
      model_file_t *file  = &files[n];
      model_fd_t *open_fd = &fds[fd];
      int32_t result;
      u32 other;
      switch (below(8))
      {
         case 0:
         case 1:
         {
            const u32 mode = 1 + below(3);
            u32 expected   = 0;
            if (file->is_written || (mode != 1 && file->num_open))
               break;
            while (expected < COUNT(fds) && fds[expected].file >= 0)
               expected++;
            if (expected == COUNT(fds))
               break;
            result = open_file(n, mode, &other);
            if (mode != 2 && !file->exists)
            {
               if (result != WFS_ENOENT)
                  fail("open of a file that is not there", (u32)result);
               break;
            }
            if (result != 0 || other != expected)
            {
               fail("open", (u32)result);
               break;
            }
            fds[other].file     = (int)n;
            fds[other].mode     = mode;
            fds[other].position = 0;
            file->exists        = true;
            file->num_open++;
            file->is_written = mode != 1;
            if (mode == 2)
               file->size = 0;
            break;
         }
         case 2:
            close_file(fd);
            if (open_fd->file >= 0)
            {
               files[open_fd->file].num_open--;
               files[open_fd->file].is_written = false;
               open_fd->file                   = -1;
            }
            break;
         case 3:
            other = below(NAMES);
            if (other == n || files[other].exists)
               break;
            make_name(name, n);
            in_path(0, name);
            make_name(name, other);
            in_path(512, name);
            result = call(s_wfssrv, below(2) ? 0x16 : 0x41, 0);
            if (result != (file->num_open ? WFS_FILE_IS_OPENED : file->exists ? 0 : WFS_ENOENT))
               fail("rename", (u32)result);
            if (result == 0)
            {
               files[other] = *file;
               file->exists = false;
            }
            break;
         case 4:
            make_name(name, n);
            in_path(0, name);
            result = call(s_wfssrv, 0x17, 0x20);
            if (result != (file->exists ? 0 : WFS_ENOENT)
                  || (!file->is_written && file->exists && out32(0) != file->size)
                  || out32(4) != 0)
               fail("attributes", out32(0));
            break;
         default:
            in16(0, fd);
            in16(0xC, fd);
            result = call(s_wfssrv, 0x1B, 4);
            if (open_fd->file < 0)
            {
               if (result != WFS_EBADFD || call(s_wfssrv, 0x20, 0) != WFS_EBADFD
                     || call(s_wfssrv, 0x22, 0) != WFS_EBADFD)
                  fail("a descriptor that is not open", fd);
               break;
            }
            if (out32(0) != files[open_fd->file].size)
               fail("size", out32(0));
            check_transfer(&files[open_fd->file], open_fd, fd);
            break;
      }
   }
   for (i = 0; i < COUNT(fds); i++)
      close_file(i);
   in_path(0, "~");
   if (call(s_wfssrv, 0x17, 0x20) != 0 || out32(4) != 0x80000000u)
      fail("a folder's attributes", out32(4));
}

/* All descriptors, a transfer from outside the memory, and paths that are too long */
static void test_limits(void)
{
   u32 i, fd;
   s_test = "limits";
   for (i = 0; i < 64; i++)
   {
      if (open_file(i, 2, &fd) != 0 || fd != i)
         fail("open", i);
   }
   if (open_file(0, 1, &fd) != WFS_EBADFD)
      fail("more descriptors than there are", 0);
   in32(0, RAM_SIZE - 8);
   in32(8, 16);
   in16(0xC, 5);
   if (call(s_wfssrv, 0x20, 0) != WFS_EINVAL || call(s_wfssrv, 0x22, 0) != WFS_EINVAL)
      fail("a transfer past the end of the memory", 0);
   for (i = 0; i < 64; i++)
      close_file(i);
}

static void test_long_paths(void)
{
   s_test = "long paths";
   memset(s_ram + AT_IN, 'a', 0x1000);
   in16(0, 600);
   if (call(s_wfssrv, 0x17, 0x20) != WFS_EINVAL || call(s_wfssrv, 0x10, 0) != WFS_EINVAL)
      fail("a path of 600 characters", 0);
   in16(0, 0);
   if (call(s_wfssrv, 0x17, 0x20) != WFS_EINVAL)
      fail("a path that does not end", 0);
   in16(0, 500);
   s_ram[AT_IN + 2] = '~';
   if (call(s_wfssrv, 0x17, 0x20) != WFS_ENOENT)
      fail("a path of 500 characters", 0);
   in16(0, 300);
   s_ram[AT_IN + 2] = '/';
   if (call(s_wfssrv, 0x10, 0) != 0)
      fail("a home of 300 characters", 0);
   s_ram[AT_IN + 2] = '~';
   s_ram[AT_IN + 3] = '/';
   if (call(s_wfssrv, 0x17, 0x20) != WFS_EINVAL)
      fail("a path of 300 characters from there", 0);
   memset(s_ram + AT_IN, 0, 0x1000);
}

static void test_hanging(void)
{
   const u32 count = 1 + below(20);
   u32 i;
   s_test = "hanging requests";
   for (i = 0; i < count; i++)
   {
      ios_ioctl_request_t request;
      memset(&request, 0, sizeof(request));
      request.base.address = 0x4000 + i * 0x40;
      request.request      = 0x2d;
      if (s_wfssrv->ops->ioctl(s_wfssrv, &request).has_reply)
         fail("replied to at once", i);
   }
   s_num_replies = 0;
   if (call(s_wfssrv, 0x03, 0) != 0 || s_num_replies != count)
      fail("not replied to", s_num_replies);
   if (call(s_wfssrv, 0x03, 0) != 0 || s_num_replies != count)
      fail("replied to twice", s_num_replies);
}

/* The others, of which some do nothing yet */
static void test_others(void)
{
   u32 i;
   s_test = "others";
   for (i = 0; i < 0x100; i++)
   {
      if (i == 0x03 || (i >= 0x0c && i <= 0x22) || i == 0x2d || i == 0x41 || i >= 0x47)
         continue;
      memset(s_ram + AT_IN, 0, 0x400);
      call(s_wfssrv, i, 0x40);
   }
}

/* ---- Archives */

typedef struct archive
{
   u8 data[0x20000];
   u32 size;
   u32 num_nodes;
   u32 names_size;
   char names[0x1000];
   struct
   {
      char path[200]; /* empty for a folder */
      u32 at;
      u32 size;
   } files[64];
} archive_t;

static u32 add_node(archive_t *a, u32 type, const char *name)
{
   const u32 node = a->num_nodes++;
   u8 *const n    = a->data + 0x20 + node * 0xC;
   const size_t s = strlen(name) + 1;
   common_write_be32(n, type << 24 | a->names_size);
   memcpy(a->names + a->names_size, name, s);
   a->names_size += (u32)s;
   return node;
}

static void add_folder(archive_t *a, const char *path, unsigned depth)
{
   u32 count = 1 + below(4);
   while (count-- && a->num_nodes < 50)
   {
      const bool is_folder = depth < 4 && below(3) == 0;
      char name[24], child[200];
      u32 node;
      sprintf(name, "%c%u", is_folder ? 'd' : 'f', (unsigned)a->num_nodes);
      sprintf(child, "%.150s%s%s", path, *path ? "/" : "", name);
      node                   = add_node(a, is_folder, name);
      a->files[node].path[0] = '\0';
      if (is_folder)
      {
         add_folder(a, child, depth + 1);
         common_write_be32(a->data + 0x20 + node * 0xC + 8, a->num_nodes);
      }
      else
         strcpy(a->files[node].path, child);
   }
}

static void make_archive(archive_t *a)
{
   u32 at, i;
   memset(a, 0, sizeof(*a));
   a->num_nodes = 0;
   add_node(a, 1, "");
   strcpy(a->files[add_node(a, 0, "default.dol")].path, "default.dol");
   strcpy(a->files[add_node(a, 0, "extension7.dol")].path, "extension7.dol");
   add_folder(a, "", 0);
   common_write_be32(a->data, 0x55AA382D);
   common_write_be32(a->data + 0x28, a->num_nodes);
   at = 0x20 + a->num_nodes * 0xC;
   memcpy(a->data + at, a->names, a->names_size);
   at += a->names_size;
   for (i = 1; i < a->num_nodes; i++)
   {
      u8 *const n = a->data + 0x20 + i * 0xC;
      if (!a->files[i].path[0])
         continue;
      a->files[i].at   = at;
      a->files[i].size = below(1500);
      common_write_be32(n + 4, at);
      common_write_be32(n + 8, a->files[i].size);
      any_bytes(a->data + at, a->files[i].size);
      at += a->files[i].size;
   }
   a->size = (at + 15) & ~15u;
}

/* ---- Titles */

static char s_directory[256];

/* What the host has at a path of the drive: 0 for data itself, 1 for another, 2 for nothing */
static int compare_file(const char *path, const u8 *data, size_t size)
{
   char name[600];
   int64_t length = 0;
   void *read     = NULL;
   int result     = 2;
   sprintf(name, "%s/vol/msc01/%s", s_directory, path);
   if (filestream_exists(name) && filestream_read_file(name, &read, &length))
      result = (size_t)length != size || (size && memcmp(read, data, size));
   free(read);
   return result;
}

static void expect_file(const char *path, const u8 *data, size_t size)
{
   const int result = compare_file(path, data, size);
   if (result)
   {
      fail(result == 1 ? "a file is not what it was" : "a file is not there", (u32)size);
      if (s_failures < 20)
         printf("   %s\n", path);
   }
}

static void expect_nothing(const char *path)
{
   char name[600];
   sprintf(name, "%s/vol/msc01/%s", s_directory, path);
   if (path_is_valid(name))
   {
      fail("there is still something", 0);
      if (s_failures < 20)
         printf("   %s\n", path);
   }
}

static void make_title(void)
{
   u8 iv[16] = {0};
   struct aes_ctx aes;
   u32 i;
   any_bytes(s_tmd, sizeof(s_tmd));
   common_write_be32(s_tmd, ES_SIGNATURE_RSA2048);
   common_write_be32(s_tmd + offsetof(es_tmd_header_t, title_id), 0x00010000);
   for (i = 0; i < 4; i++)
      s_tmd[offsetof(es_tmd_header_t, title_id) + 4 + i] = (u8)('A' + below(26));
   for (i = 0; i < 2; i++)
      s_tmd[offsetof(es_tmd_header_t, group_id) + i] = (u8)('0' + below(10));
   common_write_be16(s_tmd + offsetof(es_tmd_header_t, num_contents), 4);
   for (i = 0; i < 4; i++)
      common_write_be32(s_tmd + sizeof(es_tmd_header_t) + i * sizeof(es_content_t), 0x100 + i);

   memset(&s_ticket, 0, sizeof(s_ticket));
   common_write_be32((u8*)&s_ticket, ES_SIGNATURE_RSA2048);
   memcpy((u8*)&s_ticket + offsetof(es_ticket_t, title_id),
         s_tmd + offsetof(es_tmd_header_t, title_id), 8);
   memcpy(iv, s_tmd + offsetof(es_tmd_header_t, title_id), 8);
   any_bytes(s_title_key, sizeof(s_title_key));
   aes_init(&aes, s_common_key, 16);
   aes_cbc_encrypt(&aes, iv, s_title_key, (u8*)&s_ticket + offsetof(es_ticket_t, title_key), 16);
}

static int32_t begin(u32 type, bool goes_on)
{
   memcpy(s_ram + AT_DATA, s_tmd, sizeof(s_tmd));
   in32(0, AT_DATA);
   in32(4, sizeof(s_tmd));
   in32(32, type);
   in32(36, goes_on);
   return call(s_wfsi, 0x02, 0);
}

/* An archive as content index of the title, or its profile, in pieces */
static void import_archive(const archive_t *a, u32 index, bool is_profile)
{
   u8 iv[16] = {0};
   struct aes_ctx aes;
   u32 at = 0;

   in32(8, 0x100 + index);
   if (call(s_wfsi, is_profile ? 0x86 : 0x03, 0) != 0)
      fail("prepare", index);
   memcpy(iv, s_tmd + sizeof(es_tmd_header_t) + index * sizeof(es_content_t) + 4, 2);
   aes_init(&aes, s_title_key, 16);
   while (at < a->size)
   {
      u32 size = 16 * (1 + below(500));
      if (size > a->size - at)
         size = a->size - at;
      aes_cbc_encrypt(&aes, iv, a->data + at, s_ram + AT_DATA, size);
      in32(0xC, 0x100 + index);
      in32(0x10, AT_DATA);
      in32(0x14, size);
      if (call(s_wfsi, is_profile ? 0x87 : 0x04, 0) != 0)
         fail("import", at);
      at += size;
   }
   if (call(s_wfsi, is_profile ? 0x88 : 0x05, 0) != 0)
      fail("the end of the import", index);
}

static void expect_archive(const archive_t *a, const char *folder, bool with_default)
{
   u32 i;
   for (i = 1; i < a->num_nodes; i++)
   {
      char path[400];
      if (!a->files[i].path[0] || (i == 1 && !with_default))
         continue;
      sprintf(path, "%s/%s", folder, a->files[i].path);
      expect_file(path, a->data + a->files[i].at, a->files[i].size);
   }
}

/* The title's program and TMD, as it reads them */
static void check_title(const archive_t *a, u64 title_id, u32 group)
{
   const u32 low = (u32)title_id;
   int i;
   in32(0, (u32)(title_id >> 32));
   in32(4, low);
   in16(0x1C, group);
   if (call(s_wfsi, 0x18, 0) != 0)
      fail("change title", low);
   call(s_wfssrv, 0x12, 0);
   for (i = 0; i < 2; i++)
   {
      const u32 size = a->files[1 + i].size;
      in16(0x1e, i ? 7 : 0);
      in32(0x18, 0);
      if (call(s_wfsi, 0x90, 4) != 0 || out32(0) != size
            || common_read_be32(s_ram + AT_IN + 0x14) != size)
         fail("the program's size", out32(0));
      memset(s_ram + AT_DATA, 0, size);
      in32(0x18, AT_DATA);
      if (call(s_wfsi, 0x90, 4) != 0
            || memcmp(s_ram + AT_DATA, a->data + a->files[1 + i].at, size))
         fail("the program", size);
   }
   in16(0x1e, 9);
   if (call(s_wfsi, 0x90, 4) != WFS_ENOENT)
      fail("a program that is not there", 0);

   for (i = 0; i < 2; i++)
   {
      in32(0, (u32)(title_id >> 32));
      in32(4, low);
      in32(24, AT_DATA);
      in32(32, low);
      in16(36, group);
      memset(s_ram + AT_DATA, 0, sizeof(s_tmd));
      if (call(s_wfsi, i ? 0x8b : 0x8a, 4) != 0 || out32(0) != sizeof(s_tmd)
            || memcmp(s_ram + AT_DATA, s_tmd, sizeof(s_tmd)))
         fail("the TMD", out32(0));
   }
}

static void test_no_tmd(void)
{
   s_test = "no TMD";
   in32(0, 1);
   in32(4, 2);
   in32(24, 0);
   if (call(s_wfsi, 0x8a, 4) != WFS_ENOENT || out32(0) != 0)
      fail("the size of one that is not there", out32(0));
}

/* Content before any import: there is no key to decrypt it with. Not in the digest. */
static void test_no_key(void)
{
   const u32 digest = s_digest;
   s_test           = "no key";
   memset(s_ram + AT_IN, 0, 0x40);
   in32(0x10, AT_DATA);
   in32(0x14, 0x40);
   if (call(s_wfsi, 0x04, 0) != -10003 || call(s_wfsi, 0x87, 0) != -10003)
      fail("content without a key", 0);
   s_digest = digest;
}

static archive_t s_archive, s_patch;

static void test_install(void)
{
   char folder[64], path[128];
   const u32 title_at = offsetof(es_tmd_header_t, title_id);
   const u32 group_at = offsetof(es_tmd_header_t, group_id);
   u64 title_id;
   u32 group, kind;

   s_test = "install";
   make_title();
   title_id = common_read_be64(s_tmd + title_at);
   group    = common_read_be16(s_tmd + group_at);
   sprintf(folder, "title/%.2s/%.4s", (const char*)s_tmd + group_at,
         (const char*)s_tmd + title_at + 4);

   s_has_ticket = false;
   if (begin(0, false) != -11028)
      fail("a title without a ticket", 0);
   s_has_ticket = true;
   in32(4, 0x10);
   if (call(s_wfsi, 0x02, 0) != IPC_EINVAL)
      fail("a TMD that is too small", 0);

   /* begun and given up first */
   make_archive(&s_archive);
   if (begin(0, false) != 0 || call(s_wfsi, 0x89, 0) != 0)
      fail("begin", 0);
   import_archive(&s_archive, below(4), false);
   in32(0, 0);
   if (call(s_wfsi, 0x2f, 0) != 0)
      fail("cancel", 0);
   expect_nothing("_install");
   in32(8, 0x100);
   if (call(s_wfsi, 0x03, 0) != WFS_EINVAL)
      fail("content of an import that was given up", 0);

   if (begin(0, false) != 0)
      fail("begin", 0);
   make_archive(&s_patch);
   import_archive(&s_patch, 0, true);
   expect_archive(&s_patch, "tmp", true);
   if (call(s_wfsi, 0x89, 0) != 0)
      fail("apply the profile", 0);
   import_archive(&s_archive, 1 + below(3), false);
   if (call(s_wfsi, 0x06, 0) != 0)
      fail("finalize", 0);
   sprintf(path, "%s/content", folder);
   expect_archive(&s_archive, path, true);
   sprintf(path, "%s/meta/%08lx%08lx.tmd", folder, (unsigned long)(title_id >> 32),
         (unsigned long)(title_id & 0xffffffffu));
   expect_file(path, s_tmd, sizeof(s_tmd));
   check_title(&s_archive, title_id, group);

   s_is_installed = true;
   if (call(s_wfsi, 0x81, 0) != 0)
      fail("init", 0);
   s_is_installed = false;
   if (call(s_wfsi, 0x81, 0) != IPC_EINVAL)
      fail("init of a title that is not installed", 0);

   /* the patches: files over the title's, whose program the second kind keeps */
   for (kind = 1; kind <= 2; kind++)
   {
      s_test = kind == 1 ? "patch 1" : "patch 2";
      make_archive(&s_patch);
      if (begin(kind, false) != 0 || call(s_wfsi, 0x89, 0) != 0)
         fail("begin", kind);
      if (kind == 2)
      {
         sprintf(path, "%s/content/default.dol", folder);
         expect_nothing(path);
         in32(0, 0);
         if (call(s_wfsi, 0x2f, 0) != 0)
            fail("cancel", 0);
         expect_file(path, s_archive.data + s_archive.files[1].at, s_archive.files[1].size);
         if (begin(kind, false) != 0 || call(s_wfsi, 0x89, 0) != 0)
            fail("begin again", kind);
      }
      import_archive(&s_patch, below(4), false);
      if (kind == 1 && call(s_wfsi, 0x91, 0) != 0)
         fail("finalize the patch", 0);
      if (call(s_wfsi, 0x06, 0) != 0)
         fail("finalize", kind);
      sprintf(path, "%s/content", folder);
      expect_archive(&s_patch, path, kind == 1);
      if (kind == 1)
      {
         memcpy(s_archive.data + s_archive.files[1].at, s_patch.data + s_patch.files[1].at,
               s_archive.files[1].size < s_patch.files[1].size ? s_archive.files[1].size
                                                               : s_patch.files[1].size);
         s_archive.files[1].at   = 0;
         s_archive.files[1].size = s_patch.files[1].size;
         memcpy(s_archive.data, s_patch.data + s_patch.files[1].at, s_patch.files[1].size);
      }
      else
      {
         sprintf(path, "%s/content/default.dol", folder);
         expect_file(path, s_archive.data + s_archive.files[1].at, s_archive.files[1].size);
      }
      sprintf(path, "%s/_patch", folder);
      expect_nothing(path);
   }
}

/* A kind of import there is not */
static void test_no_kind(void)
{
   s_test = "no kind";
   if (begin(3, false) != 0 || call(s_wfsi, 0x06, 0) != WFS_EINVAL)
      fail("finalize", 0);
   in32(0, 0);
   if (call(s_wfsi, 0x2f, 0) != WFS_EINVAL)
      fail("cancel", 0);
}

/* Archives with errors in them: they are read no further than they go */
static void test_damage(void)
{
   u32 i, n;
   s_test = "damage";
   if (begin(0, false) != 0)
      fail("begin", 0);
   for (i = 0; i < 40; i++)
   {
      make_archive(&s_archive);
      for (n = below(4) + 1; n; n--)
      {
         const u32 room = below(3) ? 0x20 + s_archive.num_nodes * 0xC + s_archive.names_size : 0x2c;
         const u32 at   = below(room);
         if (at >= 4)
            s_archive.data[at] = below(2) ? 0xff : (u8)any();
      }
      if (below(4) == 0)
         s_archive.size = 16 * (1 + below(s_archive.size / 16));
      import_archive(&s_archive, 0, true);
   }
   in32(0, 0);
   call(s_wfsi, 0x2f, 0);
}

typedef struct expected
{
   u32 seed;
   u32 rounds;
   u32 digest;
} expected_t;

static const expected_t s_expected[] = {{1, 6, 0xe42a597c}, {7, 6, 0xbd3bf2df}};

int main(int argc, char **argv)
{
   const u32 rounds = argc > 2 ? (u32)strtoul(argv[2], NULL, 0) : 6;
   const u32 seed   = argc > 3 ? (u32)strtoul(argv[3], NULL, 0) : 1;
   char root[300];
   u32 i;
   if (argc < 2)
   {
      printf("wfs <directory> [rounds] [seed]\n");
      return 1;
   }
   s_seed   = seed * 2654435761u | 1;
   s_digest = 0x811C9DC5;
   any_bytes(s_common_key, sizeof(s_common_key));
   sprintf(s_directory, "%.250s", argv[1]);
   sprintf(root, "%s/", s_directory);
   common_file_set_user_path(D_WFSROOT_IDX, root);
   s_kernel.memory    = &s_memory;
   s_kernel.es.active = true;

   for (i = 0; i < rounds; i++)
   {
      common_file_delete_dir_recursively(s_directory);
      path_mkdir(s_directory);
      memset(s_ram, 0, sizeof(s_ram));
      s_wfssrv = ios_wfssrv_device_new(&s_kernel);
      s_wfsi   = ios_wfsi_device_new(&s_kernel);
      if (!s_wfssrv || !s_wfsi)
         return 1;
      strcpy((char*)s_ram + AT_IN, "msc01");
      if (call(s_wfsi, 0x82, 0) != 0)
         fail("the drive's name", 0);
      test_files();
      test_limits();
      test_hanging();
      test_others();
      test_no_key();
      test_install();
      test_no_tmd();
      test_no_kind();
      test_long_paths();
      test_damage();
      s_wfsi->ops->destroy(s_wfsi);
      s_wfssrv->ops->destroy(s_wfssrv);
   }
   for (i = 0; i < COUNT(s_expected); i++)
   {
      if (s_expected[i].seed == seed && s_expected[i].rounds == rounds
            && s_expected[i].digest != s_digest)
         fail("the digest is not what it was", s_digest);
   }
   if (argc > 4)
      printf("digest %08x\n", (unsigned)s_digest);
   printf("%s: %u rounds, %d failures\n", s_failures ? "FAIL" : "PASS", (unsigned)rounds,
         s_failures);
   return s_failures != 0;
}

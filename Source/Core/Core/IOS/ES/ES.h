// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

#include "Common/CommonTypes.h"
#include "Common/NandPaths.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/IOSC.h"

struct pointer_wrap;

typedef struct core_timing core_timing_t;
namespace DiscIO
{
enum class Platform;
}

namespace IOS::HLE
{
struct TitleContext
{
  void Clear();
  void DoState(struct pointer_wrap* p);
  void Update(const ES::TMDReader& tmd_, const ES::TicketReader& ticket_,
              DiscIO::Platform platform);

  ES::TicketReader ticket;
  ES::TMDReader tmd;
  bool active = false;
  bool first_change = true;
};

class ESDevice;

// A desired ticket version that takes whichever version is installed
constexpr int ANY_TICKET_VERSION = -1;

class ESCore final
{
public:
  explicit ESCore(Kernel& ios);
  ESCore(const ESCore& other) = delete;
  ESCore(ESCore&& other) = delete;
  ESCore& operator=(const ESCore& other) = delete;
  ESCore& operator=(ESCore&& other) = delete;
  ~ESCore();

  struct TitleImportExportContext
  {
    void DoState(struct pointer_wrap* p);

    bool valid = false;
    ES::TMDReader tmd;
    IOSC::Handle key_handle = 0;
    struct ContentContext
    {
      ContentContext() = default;
      ~ContentContext();
      ContentContext(const ContentContext&) = delete;
      ContentContext& operator=(const ContentContext&) = delete;
      // Back to no content, keeping the buffer's storage
      void Reset();
      // size bytes more at the buffer's end, or nullptr when out of memory
      u8* Append(size_t size);

      bool valid = false;
      u32 id = 0;
      u8 iv[16]{};
      // The content's bytes, grown by doubling and kept
      u8* buffer = nullptr;
      size_t buffer_size = 0;
      size_t buffer_capacity = 0;
    };
    ContentContext content;

    // Back to no import or export, keeping the content buffer's storage
    void Reset();
  };

  struct Context
  {
    void DoState(struct pointer_wrap* p);

    u16 gid = 0;
    u32 uid = 0;
    TitleImportExportContext title_import_export;
    bool active = false;
    // We use this to associate an IPC fd with an ES context.
    s32 ipc_fd = -1;
  };

  ES::TMDReader FindImportTMD(u64 title_id, Ticks ticks = {}) const;
  ES::TMDReader FindInstalledTMD(u64 title_id, Ticks ticks = {}) const;
  ES::TicketReader FindSignedTicket(u64 title_id, int desired_version = ANY_TICKET_VERSION) const;

  // Get installed titles (in /title) without checking for TMDs at all.
  // Called for each title; returning false stops the walk
  typedef bool (*TitleVisitor)(u64 title_id, void* context);
  void ForEachInstalledTitle(TitleVisitor visit, void* context) const;
  u32 GetInstalledTitleCount() const;
  // Get titles which are being imported (in /import) without checking for TMDs at all.
  void ForEachTitleImport(TitleVisitor visit, void* context) const;
  // Get titles for which there is a ticket (in /ticket).
  void ForEachTitleWithTicket(TitleVisitor visit, void* context) const;
  u32 GetTitleWithTicketCount() const;

  enum class CheckContentHashes : bool
  {
    Yes = true,
    No = false,
  };

  // Whether the content's file is installed (and, when checked, matches its hash)
  bool IsContentStored(const ES::TMDReader& tmd, const ES::Content& content,
                       CheckContentHashes check_content_hashes = CheckContentHashes::No) const;
  u16 GetStoredContentsCount(const ES::TMDReader& tmd, CheckContentHashes check_content_hashes =
                                                           CheckContentHashes::No) const;
  u32 GetSharedContentsCount() const;
  // Calls visit with each shared content's 20 byte hash; returning false stops the walk
  typedef bool (*HashVisitor)(const u8* sha1, void* context);
  void ForEachSharedContent(HashVisitor visit, void* context) const;

  // Title contents
  s32 OpenContent(const ES::TMDReader& tmd, u16 content_index, u32 uid, Ticks ticks = {});
  s32 CloseContent(u32 cfd, u32 uid, Ticks ticks = {});
  s32 ReadContent(u32 cfd, u8* buffer, u32 size, u32 uid, Ticks ticks = {});
  s32 SeekContent(u32 cfd, u32 offset, SeekMode mode, u32 uid, Ticks ticks = {});

  // Title management
  enum class TicketImportType
  {
    // Ticket may be personalised, so use console specific data for decryption if needed.
    PossiblyPersonalised,
    // Ticket is unpersonalised, so ignore any console specific decryption data.
    Unpersonalised,
  };
  enum class VerifySignature
  {
    No,
    Yes,
  };
  ReturnCode ImportTicket(const u8* ticket_bytes, size_t ticket_size, const u8* cert_chain,
                          size_t cert_chain_size,
                          TicketImportType type = TicketImportType::PossiblyPersonalised,
                          VerifySignature verify_signature = VerifySignature::Yes);
  ReturnCode ImportTmd(Context& context, const u8* tmd_bytes, size_t tmd_size, u64 caller_title_id,
                       u32 caller_title_flags);
  ReturnCode ImportTitleInit(Context& context, const u8* tmd_bytes, size_t tmd_size,
                             const u8* cert_chain, size_t cert_chain_size,
                             VerifySignature verify_signature = VerifySignature::Yes);
  ReturnCode ImportContentBegin(Context& context, u64 title_id, u32 content_id);
  ReturnCode ImportContentData(Context& context, u32 content_fd, const u8* data, u32 data_size);
  ReturnCode ImportContentEnd(Context& context, u32 content_fd);
  ReturnCode ImportTitleDone(Context& context);
  ReturnCode ImportTitleCancel(Context& context);
  ReturnCode ExportTitleInit(Context& context, u64 title_id, u8* tmd, u32 tmd_size,
                             u64 caller_title_id, u32 caller_title_flags);
  ReturnCode ExportContentBegin(Context& context, u64 title_id, u32 content_id);
  ReturnCode ExportContentData(Context& context, u32 content_fd, u8* data, u32 data_size);
  ReturnCode ExportContentEnd(Context& context, u32 content_fd);
  ReturnCode ExportTitleDone(Context& context);
  ReturnCode DeleteTitle(u64 title_id);
  ReturnCode DeleteTitleContent(u64 title_id) const;
  ReturnCode DeleteTicket(const u8* ticket_view);
  // sha1: 20 bytes
  ReturnCode DeleteSharedContent(const u8* sha1) const;
  ReturnCode DeleteContent(u64 title_id, u32 content_id) const;

  ReturnCode GetDeviceId(u32* device_id) const;
  ReturnCode GetTitleId(u64* device_id) const;

  ReturnCode VerifySign(const u8* hash, size_t hash_size, const u8* ecc_signature,
                        const u8* certs, size_t certs_size);

  // Views
  ReturnCode GetTicketFromView(const u8* ticket_view, u8* ticket, u32* ticket_size,
                               int desired_version) const;

  ReturnCode SetUpStreamKey(u32 uid, const u8* ticket_view, const ES::TMDReader& tmd, u32* handle);

  bool CreateTitleDirectories(u64 title_id, u16 group_id) const;

  enum class VerifyContainerType
  {
    TMD,
    Ticket,
    Device,
  };
  enum class VerifyMode
  {
    // Whether or not new certificates should be added to the certificate store (/sys/cert.sys).
    DoNotUpdateCertStore,
    UpdateCertStore,
  };
  // On success, if issuer_handle is non-null, the IOSC object for the issuer will be written to it.
  // The caller is responsible for using IOSC_DeleteObject.
  ReturnCode VerifyContainer(VerifyContainerType type, VerifyMode mode,
                             const ES::SignedBlobReader& signed_blob,
                             const u8* cert_chain, size_t cert_chain_size,
                             u32* issuer_handle = nullptr);
  ReturnCode VerifyContainer(VerifyContainerType type, VerifyMode mode,
                             const ES::CertReader& certificate, const u8* cert_chain,
                             size_t cert_chain_size,
                             u32 certificate_iosc_handle);

private:
  // Start a title import.
  bool InitImport(const ES::TMDReader& tmd);
  // Clean up the import content directory and move it back to /title.
  bool FinishImport(const ES::TMDReader& tmd);
  // Write a TMD for a title in /import atomically.
  bool WriteImportTMD(const ES::TMDReader& tmd);
  // Finish stale imports and clear the import directory.
  void FinishStaleImport(u64 title_id);
  static bool FinishStaleImportVisitor(u64 title_id, void* context);
  void FinishAllStaleImports();

  // Writes the content's path to out; returns false when a shared content is not in the map.
  bool GetContentPath(u64 title_id, const ES::Content& content, char* out, size_t out_size,
                      Ticks ticks = {}) const;

  bool IsActiveTitlePermittedByTicket(const u8* ticket_view) const;

  bool IsIssuerCorrect(VerifyContainerType type, const ES::CertReader& issuer_cert) const;
  // The store in one malloc'd buffer, *bytes; free() it when done.
  ReturnCode ReadCertStore(u8** bytes, size_t* size) const;
  ReturnCode WriteNewCertToStore(const ES::CertReader& cert);

  ReturnCode CheckStreamKeyPermissions(u32 uid, const u8* ticket_view,
                                       const ES::TMDReader& tmd) const;

  struct OpenedContent
  {
    bool m_opened = false;
    u64 m_fd = 0;
    u64 m_title_id = 0;
    ES::Content m_content{};
    u32 m_uid = 0;
  };

  Kernel& m_ios;

  static constexpr u32 NUM_CONTENT_SLOTS = 16;
  OpenedContent m_content_table[NUM_CONTENT_SLOTS];

  TitleContext m_title_context{};

  friend class ESDevice;
};

class ESDevice final : public EmulationDevice
{
public:
  ESDevice(EmulationKernel& ios, ESCore& core, const char* device_name);
  ESDevice(const ESDevice& other) = delete;
  ESDevice(ESDevice&& other) = delete;
  ESDevice& operator=(const ESDevice& other) = delete;
  ESDevice& operator=(ESDevice&& other) = delete;
  ~ESDevice() override;

  static void InitializeEmulationState(core_timing_t& core_timing);
  static void FinalizeEmulationState();

  ReturnCode DIVerify(const ES::TMDReader& tmd, const ES::TicketReader& ticket);
  bool LaunchTitle(u64 title_id, HangPPC hang_ppc = HangPPC::No);

  void DoState(struct pointer_wrap* p) override;

  IPCReply Open(const OpenRequest& request) override;
  IPCReply Close(u32 fd) override;
  IPCReply IOCtlV(const IOCtlVRequest& request) override;

  ESCore& GetCore() const { return m_core; }

private:
  enum
  {
    IOCTL_ES_ADDTICKET = 0x01,
    IOCTL_ES_ADDTITLESTART = 0x02,
    IOCTL_ES_ADDCONTENTSTART = 0x03,
    IOCTL_ES_ADDCONTENTDATA = 0x04,
    IOCTL_ES_ADDCONTENTFINISH = 0x05,
    IOCTL_ES_ADDTITLEFINISH = 0x06,
    IOCTL_ES_GETDEVICEID = 0x07,
    IOCTL_ES_LAUNCH = 0x08,
    IOCTL_ES_OPEN_ACTIVE_TITLE_CONTENT = 0x09,
    IOCTL_ES_READCONTENT = 0x0A,
    IOCTL_ES_CLOSECONTENT = 0x0B,
    IOCTL_ES_GETOWNEDTITLECNT = 0x0C,
    IOCTL_ES_GETOWNEDTITLES = 0x0D,
    IOCTL_ES_GETTITLECNT = 0x0E,
    IOCTL_ES_GETTITLES = 0x0F,
    IOCTL_ES_GETTITLECONTENTSCNT = 0x10,
    IOCTL_ES_GETTITLECONTENTS = 0x11,
    IOCTL_ES_GETVIEWCNT = 0x12,
    IOCTL_ES_GETVIEWS = 0x13,
    IOCTL_ES_GETTMDVIEWCNT = 0x14,
    IOCTL_ES_GETTMDVIEWS = 0x15,
    IOCTL_ES_GETCONSUMPTION = 0x16,
    IOCTL_ES_DELETETITLE = 0x17,
    IOCTL_ES_DELETETICKET = 0x18,
    IOCTL_ES_DIGETTMDVIEWSIZE = 0x19,
    IOCTL_ES_DIGETTMDVIEW = 0x1A,
    IOCTL_ES_DIGETTICKETVIEW = 0x1B,
    IOCTL_ES_DIVERIFY = 0x1C,
    IOCTL_ES_GETTITLEDIR = 0x1D,
    IOCTL_ES_GETDEVICECERT = 0x1E,
    IOCTL_ES_IMPORTBOOT = 0x1F,
    IOCTL_ES_GETTITLEID = 0x20,
    IOCTL_ES_SETUID = 0x21,
    IOCTL_ES_DELETETITLECONTENT = 0x22,
    IOCTL_ES_SEEKCONTENT = 0x23,
    IOCTL_ES_OPENCONTENT = 0x24,
    IOCTL_ES_LAUNCHBC = 0x25,
    IOCTL_ES_EXPORTTITLEINIT = 0x26,
    IOCTL_ES_EXPORTCONTENTBEGIN = 0x27,
    IOCTL_ES_EXPORTCONTENTDATA = 0x28,
    IOCTL_ES_EXPORTCONTENTEND = 0x29,
    IOCTL_ES_EXPORTTITLEDONE = 0x2A,
    IOCTL_ES_ADDTMD = 0x2B,
    IOCTL_ES_ENCRYPT = 0x2C,
    IOCTL_ES_DECRYPT = 0x2D,
    IOCTL_ES_GETBOOT2VERSION = 0x2E,
    IOCTL_ES_ADDTITLECANCEL = 0x2F,
    IOCTL_ES_SIGN = 0x30,
    IOCTL_ES_VERIFYSIGN = 0x31,
    IOCTL_ES_GETSTOREDCONTENTCNT = 0x32,
    IOCTL_ES_GETSTOREDCONTENTS = 0x33,
    IOCTL_ES_GETSTOREDTMDSIZE = 0x34,
    IOCTL_ES_GETSTOREDTMD = 0x35,
    IOCTL_ES_GETSHAREDCONTENTCNT = 0x36,
    IOCTL_ES_GETSHAREDCONTENTS = 0x37,
    IOCTL_ES_DELETESHAREDCONTENT = 0x38,
    IOCTL_ES_DIGETTMDSIZE = 0x39,
    IOCTL_ES_DIGETTMD = 0x3A,
    IOCTL_ES_DIVERIFY_WITH_VIEW = 0x3B,
    IOCTL_ES_SET_UP_STREAM_KEY = 0x3C,
    IOCTL_ES_DELETE_STREAM_KEY = 0x3D,
    IOCTL_ES_DELETE_CONTENT = 0x3E,
    IOCTL_ES_INVALID_3F = 0x3F,
    IOCTL_ES_GET_V0_TICKET_FROM_VIEW = 0x40,
    IOCTL_ES_UNKNOWN_41 = 0x41,
    IOCTL_ES_UNKNOWN_42 = 0x42,
    IOCTL_ES_GET_TICKET_SIZE_FROM_VIEW = 0x43,
    IOCTL_ES_GET_TICKET_FROM_VIEW = 0x44,
    IOCTL_ES_CHECKKOREAREGION = 0x45,
  };

  // ES can only have 3 contexts at one time.
  using Context = ESCore::Context;
  static constexpr int NUM_CONTEXTS = 3;

  // Title management
  IPCReply ImportTicket(const IOCtlVRequest& request);
  IPCReply ImportTmd(Context& context, const IOCtlVRequest& request);
  IPCReply ImportTitleInit(Context& context, const IOCtlVRequest& request);
  IPCReply ImportContentBegin(Context& context, const IOCtlVRequest& request);
  IPCReply ImportContentData(Context& context, const IOCtlVRequest& request);
  IPCReply ImportContentEnd(Context& context, const IOCtlVRequest& request);
  IPCReply ImportTitleDone(Context& context, const IOCtlVRequest& request);
  IPCReply ImportTitleCancel(Context& context, const IOCtlVRequest& request);
  IPCReply ExportTitleInit(Context& context, const IOCtlVRequest& request);
  IPCReply ExportContentBegin(Context& context, const IOCtlVRequest& request);
  IPCReply ExportContentData(Context& context, const IOCtlVRequest& request);
  IPCReply ExportContentEnd(Context& context, const IOCtlVRequest& request);
  IPCReply ExportTitleDone(Context& context, const IOCtlVRequest& request);
  IPCReply DeleteTitle(const IOCtlVRequest& request);
  IPCReply DeleteTitleContent(const IOCtlVRequest& request);
  IPCReply DeleteTicket(const IOCtlVRequest& request);
  IPCReply DeleteSharedContent(const IOCtlVRequest& request);
  IPCReply DeleteContent(const IOCtlVRequest& request);

  // Device identity and encryption
  IPCReply GetDeviceId(const IOCtlVRequest& request);
  IPCReply GetDeviceCertificate(const IOCtlVRequest& request);
  IPCReply CheckKoreaRegion(const IOCtlVRequest& request);
  IPCReply Sign(const IOCtlVRequest& request);
  IPCReply VerifySign(const IOCtlVRequest& request);
  IPCReply Encrypt(u32 uid, const IOCtlVRequest& request);
  IPCReply Decrypt(u32 uid, const IOCtlVRequest& request);

  // Misc
  IPCReply SetUID(u32 uid, const IOCtlVRequest& request);
  IPCReply GetTitleDirectory(const IOCtlVRequest& request);
  IPCReply GetTitleId(const IOCtlVRequest& request);
  IPCReply GetConsumption(const IOCtlVRequest& request);
  IPCReply Launch(const IOCtlVRequest& request);
  IPCReply LaunchBC(const IOCtlVRequest& request);
  IPCReply DIVerify(const IOCtlVRequest& request);
  IPCReply SetUpStreamKey(const Context& context, const IOCtlVRequest& request);
  IPCReply DeleteStreamKey(const IOCtlVRequest& request);

  // Title contents
  IPCReply OpenActiveTitleContent(u32 uid, const IOCtlVRequest& request);
  IPCReply OpenContent(u32 uid, const IOCtlVRequest& request);
  IPCReply ReadContent(u32 uid, const IOCtlVRequest& request);
  IPCReply CloseContent(u32 uid, const IOCtlVRequest& request);
  IPCReply SeekContent(u32 uid, const IOCtlVRequest& request);

  // Title information
  IPCReply GetTitleCount(size_t title_count, const IOCtlVRequest& request);
  IPCReply GetOwnedTitleCount(const IOCtlVRequest& request);
  IPCReply GetOwnedTitles(const IOCtlVRequest& request);
  IPCReply GetTitleCount(const IOCtlVRequest& request);
  IPCReply GetTitles(const IOCtlVRequest& request);
  IPCReply GetBoot2Version(const IOCtlVRequest& request);
  IPCReply GetStoredContentsCount(const ES::TMDReader& tmd, const IOCtlVRequest& request);
  IPCReply GetStoredContents(const ES::TMDReader& tmd, const IOCtlVRequest& request);
  IPCReply GetStoredContentsCount(const IOCtlVRequest& request);
  IPCReply GetStoredContents(const IOCtlVRequest& request);
  IPCReply GetTMDStoredContentsCount(const IOCtlVRequest& request);
  IPCReply GetTMDStoredContents(const IOCtlVRequest& request);
  IPCReply GetStoredTMDSize(const IOCtlVRequest& request);
  IPCReply GetStoredTMD(const IOCtlVRequest& request);
  IPCReply GetSharedContentsCount(const IOCtlVRequest& request) const;
  IPCReply GetSharedContents(const IOCtlVRequest& request) const;

  // Views for tickets and TMDs
  IPCReply GetTicketViewCount(const IOCtlVRequest& request);
  IPCReply GetTicketViews(const IOCtlVRequest& request);
  IPCReply GetV0TicketFromView(const IOCtlVRequest& request);
  IPCReply GetTicketSizeFromView(const IOCtlVRequest& request);
  IPCReply GetTicketFromView(const IOCtlVRequest& request);
  IPCReply GetTMDViewSize(const IOCtlVRequest& request);
  IPCReply GetTMDViews(const IOCtlVRequest& request);
  IPCReply DIGetTicketView(const IOCtlVRequest& request);
  IPCReply DIGetTMDViewSize(const IOCtlVRequest& request);
  IPCReply DIGetTMDView(const IOCtlVRequest& request);
  IPCReply DIGetTMDSize(const IOCtlVRequest& request);
  IPCReply DIGetTMD(const IOCtlVRequest& request);

  // nullptr when there is none.
  Context* FindActiveContext(s32 fd);
  Context* FindInactiveContext();

  bool LaunchIOS(u64 ios_title_id, HangPPC hang_ppc);
  bool LaunchPPCTitle(u64 title_id);

  void FinishInit();

  s32 WriteSystemFile(const char* path, const u8* data, u32 size, Ticks ticks = {});
  s32 WriteLaunchFile(const ES::TMDReader& tmd, Ticks ticks = {});
  bool BootstrapPPC();

  ESCore& m_core;
  Context m_contexts[NUM_CONTEXTS];
  char m_pending_ppc_boot_content_path[COMMON_NAND_PATH_SIZE] = {};
};
}  // namespace IOS::HLE

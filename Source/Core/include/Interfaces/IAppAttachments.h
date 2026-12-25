#ifndef SMATCHET_INTERFACES_IAPP_ATTACHMENTS_H
#define SMATCHET_INTERFACES_IAPP_ATTACHMENTS_H

// Narrow facet for attachment open / preview-download — AppController fan-in Phase 5
// (docs/plans/appcontroller-fan-in-phase5-facets.md). AppController implements it; the
// attach.* command TU depends on this instead of the full AppController.h. No per-frame
// method. Rank-0 leaf (Interfaces/); only string params and an enum.

#include <string>

/// What became of a request to open an attachment.
enum class AttachmentOpenOutcome {
    NotOpened,       // nothing could be started
    OpenedInViewer,  // handed to the system viewer or the in-app preview
    OpenedInBrowser, // the link was opened instead of a downloaded copy
    ShownInFolder,   // downloaded, but not of a kind that is opened directly: its folder is shown
};

class IAppAttachments {
  public:
    virtual ~IAppAttachments() = default;

    virtual AttachmentOpenOutcome OpenAttachment(const std::string& url, const std::string& filename,
                                                 const std::string& mimeType) = 0;
    virtual bool DownloadAttachmentForPreview(const std::string& url, const std::string& filename,
                                              const std::string& mimeType, std::string* outError = nullptr) = 0;
};

#endif // SMATCHET_INTERFACES_IAPP_ATTACHMENTS_H

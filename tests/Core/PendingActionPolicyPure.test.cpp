// PendingActionPolicyPure doctest — the exactly-once decisions of the pending-action queue (Quality
// Pillar 6): the state a failed send leaves an action in, whether an interrupted comment already
// reached the tracker, and the comment payload round trip. Pure — no I/O.

#include "PendingActionPolicyPure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using smatchet::pendingaction::BuildCommentActionPayload;
using smatchet::pendingaction::BuildWorklogActionPayload;
using smatchet::pendingaction::CommentAlreadyPosted;
using smatchet::pendingaction::kCommentDedupeWindowSec;
using smatchet::pendingaction::NormalizeCommentForDedupe;
using smatchet::pendingaction::ParseCommentActionPayload;
using smatchet::pendingaction::ParseWorklogActionPayload;
using smatchet::pendingaction::StateAfterFailedDedupeCheck;
using smatchet::pendingaction::StateAfterFailedSend;
using smatchet::pendingaction::WorklogActionPayload;

namespace {

const std::int64_t kQueuedAt = 1700000000;

TrackerIssueComment Comment(const std::string& body, std::int64_t createdAtSec) {
    TrackerIssueComment c;
    c.Id = "c";
    c.Author = "Ana";
    c.Body = body;
    c.CreatedAtSec = createdAtSec;
    c.UpdatedAtSec = createdAtSec;
    return c;
}

} // namespace

TEST_CASE("StateAfterFailedSend — a rejection is final, a maybe-landed send is ambiguous") {
    const std::string pending = PendingActionState::kPending;
    const std::string ambiguous = PendingActionState::kAmbiguous;
    CHECK(std::string(StateAfterFailedSend(PendingActionKind::CommentAdd, TrackerErrorInvalidRequest("bad", 400))) ==
          "");
    CHECK(std::string(StateAfterFailedSend(PendingActionKind::CommentAdd, TrackerErrorAuth("no", 401))) == "");
    CHECK(std::string(StateAfterFailedSend(PendingActionKind::CommentAdd, TrackerErrorNotFound("gone"))) == "");
    CHECK(StateAfterFailedSend(PendingActionKind::CommentAdd, TrackerErrorTransport("timeout")) == ambiguous);
    CHECK(StateAfterFailedSend(PendingActionKind::CommentAdd, TrackerErrorServer("502", 502)) == ambiguous);
    CHECK(StateAfterFailedSend(PendingActionKind::CommentAdd, TrackerErrorRateLimited("slow down")) == pending);
    CHECK(StateAfterFailedSend(PendingActionKind::WorklogAdd, TrackerErrorTransport("timeout")) == ambiguous);
    // Watching twice is harmless, so a watch is simply retried.
    CHECK(StateAfterFailedSend(PendingActionKind::WatchAdd, TrackerErrorTransport("timeout")) == pending);
    TrackerError waits = TrackerErrorInvalidRequest("no project yet");
    waits.WaitsForSetup = true;
    CHECK(StateAfterFailedSend(PendingActionKind::CommentAdd, waits) == pending);
    CHECK(StateAfterFailedSend(PendingActionKind::WatchAdd, TrackerErrorServer("503", 503)) == pending);
}

TEST_CASE("StateAfterFailedDedupeCheck — a failed check stays ambiguous unless it proves the comment unresolvable") {
    const std::string ambiguous = PendingActionState::kAmbiguous;
    // Jira's comment fetch reports these kinds for a network blip, a 5xx and a 429: none is the tracker
    // refusing the comment, so none may archive it.
    CHECK(StateAfterFailedDedupeCheck(TrackerErrorTransport("connection reset")) == ambiguous);
    CHECK(StateAfterFailedDedupeCheck(TrackerErrorServer("503", 503)) == ambiguous);
    CHECK(StateAfterFailedDedupeCheck(TrackerErrorRateLimited("slow down")) == ambiguous);
    CHECK(StateAfterFailedDedupeCheck(TrackerErrorParse("truncated page")) == ambiguous);
    CHECK(StateAfterFailedDedupeCheck(TrackerErrorUnknown("unclassified")) == ambiguous);
    CHECK(std::string(StateAfterFailedDedupeCheck(TrackerErrorAuth("no", 401))) == "");
    CHECK(std::string(StateAfterFailedDedupeCheck(TrackerErrorNotFound("gone"))) == "");
    CHECK(std::string(StateAfterFailedDedupeCheck(TrackerErrorInvalidRequest("bad", 400))) == "");
}

TEST_CASE("StateAfterFailedSend — a request that never left the machine stays plainly pending") {
    // A DNS / connect failure proves the tracker never saw it: resend it, no ambiguity check or review.
    TrackerError refused = TrackerErrorTransport("connection refused");
    refused.RequestNotSent = true;
    const std::string pending = PendingActionState::kPending;
    CHECK(StateAfterFailedSend(PendingActionKind::CommentAdd, refused) == pending);
    CHECK(StateAfterFailedSend(PendingActionKind::WorklogAdd, refused) == pending);
    CHECK(StateAfterFailedSend(PendingActionKind::WatchAdd, refused) == pending);
    // So does an unreadable answer to a lookup the send needs; an unreadable answer to the send itself does not.
    TrackerError unread = TrackerErrorParse("the answer is not JSON");
    CHECK(std::string(StateAfterFailedSend(PendingActionKind::CommentAdd, unread)).empty());
    unread.RequestNotSent = true;
    CHECK(StateAfterFailedSend(PendingActionKind::CommentAdd, unread) == pending);
}

TEST_CASE("StateAfterFailedSend — a temporary redirect can pass, a permanent one is a wrong address") {
    const std::string ambiguous = PendingActionState::kAmbiguous;
    for (const int status : {302, 303}) {
        CAPTURE(status);
        // Not proof that nothing was posted, so the tracker is asked before the comment goes out again.
        CHECK(StateAfterFailedSend(PendingActionKind::CommentAdd, TrackerErrorFromHttpStatus(status, "")) == ambiguous);
    }
    for (const int status : {301, 304, 307, 308}) {
        CAPTURE(status);
        CHECK(std::string(StateAfterFailedSend(PendingActionKind::CommentAdd, TrackerErrorFromHttpStatus(status, "")))
                  .empty());
    }
}

TEST_CASE("NormalizeCommentForDedupe — keeps letters, digits and non-ASCII; drops formatting") {
    CHECK(NormalizeCommentForDedupe("**Fixed** in `v2.1`,\r\nsee [PR](http://x)!") == "fixedinv21seeprhttpx");
    CHECK(NormalizeCommentForDedupe("Caf\xc3\xa9 OK") == "caf\xc3\xa9ok");
    CHECK(NormalizeCommentForDedupe("  --- \n").empty());
}

TEST_CASE("CommentAlreadyPosted — matches the landed comment despite a formatting round trip") {
    const std::string queued = "Fixed in *v2* - see notes\nthanks";
    std::vector<TrackerIssueComment> fetched;
    fetched.push_back(Comment("an older, unrelated comment", kQueuedAt - 3600));
    fetched.push_back(Comment("Fixed in _v2_ \\- see notes  \nthanks", kQueuedAt + 3));
    CHECK(CommentAlreadyPosted(fetched, queued, kQueuedAt));
}

TEST_CASE("CommentAlreadyPosted — an identical comment from before the window does not count") {
    std::vector<TrackerIssueComment> fetched;
    fetched.push_back(Comment("+1", kQueuedAt - kCommentDedupeWindowSec - 1));
    CHECK_FALSE(CommentAlreadyPosted(fetched, "+1", kQueuedAt));
    fetched.push_back(Comment("+1", kQueuedAt - kCommentDedupeWindowSec));
    CHECK(CommentAlreadyPosted(fetched, "+1", kQueuedAt));
}

TEST_CASE("CommentAlreadyPosted — different text, or nothing fetched, is not a match") {
    std::vector<TrackerIssueComment> fetched;
    CHECK_FALSE(CommentAlreadyPosted(fetched, "hello", kQueuedAt));
    fetched.push_back(Comment("hello there", kQueuedAt));
    CHECK_FALSE(CommentAlreadyPosted(fetched, "hello", kQueuedAt));
    CHECK_FALSE(CommentAlreadyPosted(fetched, "", kQueuedAt));
    fetched.push_back(Comment(":)", kQueuedAt)); // a token with an empty id leaves no login to compare
    CHECK_FALSE(CommentAlreadyPosted(fetched, "[@Bob](mention:)", kQueuedAt));
}

TEST_CASE("CommentAlreadyPosted — a body with no letters or digits compares its trimmed text") {
    std::vector<TrackerIssueComment> fetched;
    fetched.push_back(Comment(":(", kQueuedAt));
    CHECK_FALSE(CommentAlreadyPosted(fetched, ":)", kQueuedAt));
    fetched.push_back(Comment(" :)\r\n", kQueuedAt));
    CHECK(CommentAlreadyPosted(fetched, ":)", kQueuedAt));
}

TEST_CASE("CommentAlreadyPosted — a mention comes back as a name or as a login") {
    const std::string queued = "[@Jo Doe](mention:jdoe) and [@Al](mention:al-b), please look";
    CHECK(CommentAlreadyPosted({Comment("@Jo Doe and @Al, please look", kQueuedAt)}, queued, kQueuedAt));
    CHECK(CommentAlreadyPosted({Comment("@jdoe and @al-b, please look", kQueuedAt)}, queued, kQueuedAt));
    CHECK_FALSE(CommentAlreadyPosted({Comment("@someone and @al-b, please look", kQueuedAt)}, queued, kQueuedAt));
}

TEST_CASE("CommentAlreadyPosted — a Linear profile address typed by hand comes back as a name") {
    const std::string address = "https://linear.app/acme/profiles/jdoe";
    CHECK(CommentAlreadyPosted({Comment("see @jdoe please", kQueuedAt)}, "see " + address + " please", kQueuedAt));
    CHECK(CommentAlreadyPosted({Comment("see @jdoe", kQueuedAt)}, "see [this person](" + address + ")", kQueuedAt));
    CHECK(CommentAlreadyPosted({Comment("see " + address, kQueuedAt)}, "see " + address, kQueuedAt)); // elsewhere
    // A name without letters or digits leaves nothing to compare.
    CHECK_FALSE(CommentAlreadyPosted({Comment(":)", kQueuedAt)}, "https://linear.app/acme/profiles/-", kQueuedAt));
}

TEST_CASE("Comment action payload — round trip, and malformed input is rejected") {
    std::string body;
    std::int64_t created = 0;
    REQUIRE(
        ParseCommentActionPayload(BuildCommentActionPayload("line 1\n\"quoted\" \xc3\xa9", kQueuedAt), body, created));
    CHECK(body == "line 1\n\"quoted\" \xc3\xa9");
    CHECK(created == kQueuedAt);

    CHECK_FALSE(ParseCommentActionPayload("not json", body, created));
    CHECK_FALSE(ParseCommentActionPayload("[1,2]", body, created));
    CHECK_FALSE(ParseCommentActionPayload("{\"created\":1}", body, created));
    CHECK_FALSE(ParseCommentActionPayload("{\"body\":\"\"}", body, created));
    REQUIRE(ParseCommentActionPayload("{\"body\":\"no time\"}", body, created));
    CHECK(created == 0);
    REQUIRE(ParseCommentActionPayload("{\"body\":\"early\",\"created\":-5}", body, created));
    CHECK(created == 0); // out of range reads as no time
}

TEST_CASE("Worklog action payload — round trip, and a missing time spent is rejected") {
    WorklogActionPayload in;
    in.TimeSpent = "2h 15m";
    in.TimeRemaining = "";
    in.AdjustEstimate = "auto";
    in.Description = "line 1\n\"quoted\" \xc3\xa9";
    in.Started = "2026-09-27T09:00:00.000+0000";
    WorklogActionPayload out;
    REQUIRE(ParseWorklogActionPayload(BuildWorklogActionPayload(in), out));
    CHECK(out.TimeSpent == in.TimeSpent);
    CHECK(out.TimeRemaining.empty());
    CHECK(out.AdjustEstimate == "auto");
    CHECK(out.Description == in.Description);
    CHECK(out.Started == in.Started);

    CHECK_FALSE(ParseWorklogActionPayload("not json", out));
    CHECK_FALSE(ParseWorklogActionPayload("[1]", out));
    CHECK_FALSE(ParseWorklogActionPayload("{\"description\":\"no time\"}", out));
    CHECK_FALSE(ParseWorklogActionPayload("{\"timeSpent\":5}", out)); // wrong type
    REQUIRE(ParseWorklogActionPayload("{\"timeSpent\":\"1h\"}", out));
    CHECK(out.TimeSpent == "1h");
    CHECK(out.Description.empty());
}

TEST_CASE("SendingClaimLeaseSec — twice the tracker timeout plus slack, clamped to 120 s .. kMaxSendingClaimLeaseSec") {
    using smatchet::pendingaction::SendingClaimLeaseSec;
    CHECK(SendingClaimLeaseSec(0) == 120);
    CHECK(SendingClaimLeaseSec(-5000) == 120);
    CHECK(SendingClaimLeaseSec(30000) == 120);   // the default: 2 * 30 + 60
    CHECK(SendingClaimLeaseSec(60000) == 180);   // 2 * 60 + 60
    CHECK(SendingClaimLeaseSec(600000) == 1260); // the largest tunable timeout hits the cap exactly
    CHECK(SendingClaimLeaseSec(1000000) == kMaxSendingClaimLeaseSec);
    // An upload outlives the ordinary lease, so it gets its own timeout on top.
    using smatchet::pendingaction::AttachmentClaimLeaseSec;
    CHECK(AttachmentClaimLeaseSec(300000, 30000) == 420);  // the defaults
    CHECK(AttachmentClaimLeaseSec(900000, 30000) == 1020); // the largest upload timeout still fits
    CHECK(AttachmentClaimLeaseSec(900000, 600000) == kMaxSendingClaimLeaseSec);
    CHECK(AttachmentClaimLeaseSec(-1, 30000) == 120);
}

TEST_CASE("StateAfterFailedSend — an attachment cancelled by a quit is kept, never refused") {
    TrackerError cancelled;
    cancelled.Kind = TrackerErrorKind::Cancelled;
    CHECK(std::string(smatchet::pendingaction::StateAfterFailedSend(PendingActionKind::AttachmentAdd, cancelled)) ==
          PendingActionState::kPending);
}

TEST_CASE("An action payload with an impossible queued time reads as 0") {
    std::string body;
    std::int64_t created = -1;
    REQUIRE(smatchet::pendingaction::ParseCommentActionPayload(R"({"body":"x","created":-9223372036854775808})", body,
                                                               created));
    CHECK(created == 0);
    REQUIRE(smatchet::pendingaction::ParseCommentActionPayload(R"({"body":"x","created":18446744073709551615})", body,
                                                               created));
    CHECK(created == 0);
}

TEST_CASE("IsForeignLiveClaim — only a fresh claim by another process on a `sending` row") {
    using smatchet::pendingaction::IsForeignLiveClaim;
    PendingActionRecord row;
    row.State = PendingActionState::kSending;
    row.ClaimedAtEpochSec = 1000;
    row.ClaimIsOwn = false;
    CHECK(IsForeignLiveClaim(row, 1050, 120));       // 50 s old, inside the lease
    CHECK_FALSE(IsForeignLiveClaim(row, 1120, 120)); // exactly the lease: expired
    CHECK_FALSE(IsForeignLiveClaim(row, 5000, 120)); // long expired
    CHECK(IsForeignLiveClaim(row, 960, 120));        // a clock set back: the age is taken as an absolute value
    CHECK_FALSE(IsForeignLiveClaim(row, 100, 120));  // ... but a claim from the far future is not honoured forever
    row.ClaimIsOwn = true;
    CHECK_FALSE(IsForeignLiveClaim(row, 1050, 120)); // our own claim is ours to continue
    row.ClaimIsOwn = false;
    row.ClaimedAtEpochSec = 0;
    CHECK_FALSE(IsForeignLiveClaim(row, 1050, 120)); // never claimed
    row.ClaimedAtEpochSec = 1000;
    row.State = PendingActionState::kAmbiguous;
    CHECK_FALSE(IsForeignLiveClaim(row, 1050, 120)); // only `sending` rows are claims
}

namespace {

const std::string kStagedA(32, 'a');
const std::string kStagedB(32, 'b');

smatchet::pendingaction::AttachmentActionPayload Attachment(const std::string& stagedId) {
    smatchet::pendingaction::AttachmentActionPayload a;
    a.StagedId = stagedId;
    a.FileName = "shot.png";
    a.SizeBytes = 2048;
    a.Sha256 = std::string(64, '0');
    a.CreatedAtSec = kQueuedAt;
    return a;
}

PendingActionRecord AttachmentRow(const std::string& stagedId, const char* state) {
    PendingActionRecord row;
    row.BackendKey = "jira|site";
    row.Kind = PendingActionKindWire(PendingActionKind::AttachmentAdd);
    row.State = state;
    row.PayloadJson = smatchet::pendingaction::BuildAttachmentActionPayload(Attachment(stagedId));
    return row;
}

} // namespace

TEST_CASE("Attachment action kind — wire value round trip and the comment rules after a failed send") {
    PendingActionKind kind = PendingActionKind::CommentAdd;
    REQUIRE(ParsePendingActionKind("attachment_add", kind));
    CHECK(kind == PendingActionKind::AttachmentAdd);

    TrackerError maybeLanded = TrackerErrorTransport("timeout");
    CHECK(std::string(StateAfterFailedSend(kind, maybeLanded)) == PendingActionState::kAmbiguous);
    maybeLanded.RequestNotSent = true;
    CHECK(std::string(StateAfterFailedSend(kind, maybeLanded)) == PendingActionState::kPending);
    CHECK(std::string(StateAfterFailedSend(kind, TrackerErrorInvalidRequest("no"))).empty());
}

TEST_CASE("Attachment action payload — round trip, no path, and malformed input is rejected") {
    using smatchet::pendingaction::AttachmentActionPayload;
    using smatchet::pendingaction::BuildAttachmentActionPayload;
    using smatchet::pendingaction::ParseAttachmentActionPayload;
    AttachmentActionPayload out;
    REQUIRE(ParseAttachmentActionPayload(BuildAttachmentActionPayload(Attachment(kStagedA)), out));
    CHECK(out.StagedId == kStagedA);
    CHECK(out.FileName == "shot.png");
    CHECK(out.SizeBytes == 2048);
    CHECK(out.Sha256 == std::string(64, '0'));
    CHECK(out.CreatedAtSec == kQueuedAt);

    AttachmentActionPayload bad = Attachment("../../etc");
    CHECK_FALSE(ParseAttachmentActionPayload(BuildAttachmentActionPayload(bad), out));
    bad = Attachment(kStagedA);
    bad.Sha256 = "short";
    CHECK_FALSE(ParseAttachmentActionPayload(BuildAttachmentActionPayload(bad), out));
    bad = Attachment(kStagedA);
    bad.FileName.clear();
    CHECK_FALSE(ParseAttachmentActionPayload(BuildAttachmentActionPayload(bad), out));
    CHECK_FALSE(ParseAttachmentActionPayload("not json", out));
    const std::string negative = "{\"stagedId\":\"" + kStagedA + "\",\"fileName\":\"a\",\"size\":-1,\"sha256\":\"" +
                                 std::string(64, '0') + "\"}";
    CHECK_FALSE(ParseAttachmentActionPayload(negative, out));
    CHECK(out.StagedId == kStagedA); // a failed parse leaves the output alone
}

TEST_CASE("AttachmentAlreadyUploaded — name, size and time must all match") {
    using smatchet::pendingaction::AttachmentAlreadyUploaded;
    TrackerIssueAttachment a;
    a.FileName = "shot.png";
    a.SizeBytes = 2048;
    a.CreatedAtSec = kQueuedAt - kCommentDedupeWindowSec;
    CHECK(AttachmentAlreadyUploaded({a}, Attachment(kStagedA)));
    CHECK_FALSE(AttachmentAlreadyUploaded({}, Attachment(kStagedA)));
    TrackerIssueAttachment other = a;
    other.CreatedAtSec -= 1;
    CHECK_FALSE(AttachmentAlreadyUploaded({other}, Attachment(kStagedA)));
    other = a;
    other.SizeBytes = 2049;
    CHECK_FALSE(AttachmentAlreadyUploaded({other}, Attachment(kStagedA)));
    other = a;
    other.FileName = "shot2.png";
    CHECK_FALSE(AttachmentAlreadyUploaded({other}, Attachment(kStagedA)));
}

TEST_CASE("Comment awaitStaged — absent by default, round trips, and rejects an id that is not a staged id") {
    using smatchet::pendingaction::ParseCommentAwaitStaged;
    CHECK(BuildCommentActionPayload("hi", kQueuedAt).find("awaitStaged") == std::string::npos);
    std::vector<std::string> ids{"stale"};
    REQUIRE(ParseCommentAwaitStaged(BuildCommentActionPayload("hi", kQueuedAt), ids));
    CHECK(ids.empty());
    const std::string waiting = BuildCommentActionPayload("hi", kQueuedAt, {kStagedA, kStagedB});
    REQUIRE(ParseCommentAwaitStaged(waiting, ids));
    CHECK(ids == std::vector<std::string>{kStagedA, kStagedB});
    std::string body;
    std::int64_t created = 0;
    REQUIRE(ParseCommentActionPayload(waiting, body, created));
    CHECK(body == "hi");
    CHECK_FALSE(ParseCommentAwaitStaged("{\"body\":\"x\",\"awaitStaged\":[\"nope\"]}", ids));
    CHECK_FALSE(ParseCommentAwaitStaged("{\"body\":\"x\",\"awaitStaged\":7}", ids));
}

TEST_CASE("CommentWaitsForAttachments — only a live upload of an awaited file on the same site holds it") {
    using smatchet::pendingaction::CommentWaitsForAttachments;
    const std::vector<std::string> await{kStagedA};
    for (const char* state :
         {PendingActionState::kPending, PendingActionState::kSending, PendingActionState::kAmbiguous}) {
        CHECK(CommentWaitsForAttachments(await, {AttachmentRow(kStagedA, state)}, "jira|site"));
    }
    CHECK_FALSE(
        CommentWaitsForAttachments(await, {AttachmentRow(kStagedA, PendingActionState::kNeedsReview)}, "jira|site"));
    CHECK_FALSE(
        CommentWaitsForAttachments(await, {AttachmentRow(kStagedB, PendingActionState::kPending)}, "jira|site"));
    CHECK_FALSE(CommentWaitsForAttachments(await, {AttachmentRow(kStagedA, PendingActionState::kPending)}, "other"));
    CHECK_FALSE(CommentWaitsForAttachments(await, {}, "jira|site"));
    CHECK_FALSE(CommentWaitsForAttachments({}, {AttachmentRow(kStagedA, PendingActionState::kPending)}, "jira|site"));
}

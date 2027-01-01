// UpdateInstallerSignaturePolicy — the auto-updater must not launch a downloaded installer whose
// Authenticode verification failed (GitHub HTTPS authenticates the transport, not the artifact).
// ShouldLaunchDownloadedInstaller() maps the raw WinVerifyTrust status to the launch decision and
// the user-facing refusal reason; nothing forgives a failed check. Pure logic, so this exercises
// the header-inline policy directly with no Win32 / wintrust surface.

#include "AttachmentAppUpdateService.h"

#include <doctest/doctest.h>

#include <string>

using namespace smatchet::app_update;

TEST_CASE("ShouldLaunchDownloadedInstaller launches a trusted installer with no error") {
    std::string error = "stale";
    CHECK(ShouldLaunchDownloadedInstaller(kInstallerTrustOk, error));
    CHECK(error.empty());
}

TEST_CASE("ShouldLaunchDownloadedInstaller refuses an unsigned installer") {
    std::string error;
    CHECK_FALSE(ShouldLaunchDownloadedInstaller(kInstallerTrustNoSignature, error));
    CHECK(error.find("not code-signed") != std::string::npos);
    CHECK(error.find("not applied") != std::string::npos);
}

TEST_CASE("ShouldLaunchDownloadedInstaller refuses an untrusted-root signature") {
    std::string error;
    CHECK_FALSE(ShouldLaunchDownloadedInstaller(kInstallerTrustUntrustedRoot, error));
    CHECK(error.find("trusted root") != std::string::npos);
}

TEST_CASE("ShouldLaunchDownloadedInstaller refuses expired / distrusted / policy-blocked chains") {
    std::string error;
    CHECK_FALSE(ShouldLaunchDownloadedInstaller(kInstallerTrustExpiredCert, error));
    CHECK(error.find("expired") != std::string::npos);
    CHECK_FALSE(ShouldLaunchDownloadedInstaller(kInstallerTrustExplicitDistrust, error));
    CHECK(error.find("distrusted") != std::string::npos);
    CHECK_FALSE(ShouldLaunchDownloadedInstaller(kInstallerTrustSecurityPolicy, error));
    CHECK(error.find("security policy") != std::string::npos);
}

TEST_CASE("ShouldLaunchDownloadedInstaller refuses an unknown status and names it") {
    std::string error;
    CHECK_FALSE(ShouldLaunchDownloadedInstaller(12345L, error));
    CHECK(error.find("12345") != std::string::npos);
}

TEST_CASE("ShouldLaunchDownloadedInstaller refuses a signature that does not match the file") {
    std::string error;
    CHECK_FALSE(ShouldLaunchDownloadedInstaller(kInstallerTrustBadDigest, error));
    CHECK(error.find("tampered") != std::string::npos);
}

TEST_CASE("ShouldLaunchDownloadedInstaller accepts exactly one status") {
    // Every other value is a refusal with a reason: there is no second argument that could forgive one.
    for (const long status : {kInstallerTrustNoSignature, kInstallerTrustUntrustedRoot, kInstallerTrustExpiredCert,
                              kInstallerTrustExplicitDistrust, kInstallerTrustSecurityPolicy, kInstallerTrustBadDigest,
                              kInstallerTrustRevoked, 1L, -1L, 12345L}) {
        std::string error;
        CAPTURE(status);
        CHECK_FALSE(ShouldLaunchDownloadedInstaller(status, error));
        CHECK(error.find("Update was not applied") == 0);
    }
}

TEST_CASE("DescribeInstallerTrustStatus maps every mirrored wintrust status to a distinct reason") {
    const std::string noSig = DescribeInstallerTrustStatus(kInstallerTrustNoSignature);
    const std::string expired = DescribeInstallerTrustStatus(kInstallerTrustExpiredCert);
    const std::string untrusted = DescribeInstallerTrustStatus(kInstallerTrustUntrustedRoot);
    const std::string distrust = DescribeInstallerTrustStatus(kInstallerTrustExplicitDistrust);
    const std::string digest = DescribeInstallerTrustStatus(kInstallerTrustBadDigest);
    const std::string policy = DescribeInstallerTrustStatus(kInstallerTrustSecurityPolicy);
    CHECK(noSig != expired);
    CHECK(expired != untrusted);
    CHECK(untrusted != distrust);
    CHECK(distrust != digest);
    CHECK(digest != policy);
    CHECK(policy != noSig);
}

// ---------------------------------------------------------------------------
// Revocation, the publisher pin, and where the installer may be downloaded from.
// ---------------------------------------------------------------------------

TEST_CASE("a revoked signing certificate is refused, and the refusal says that it was revoked") {
    std::string error;
    CHECK_FALSE(ShouldLaunchDownloadedInstaller(kInstallerTrustRevoked, error));
    CHECK(error.find("revoked") != std::string::npos);
    // "Revoked" is an answer, not a failed lookup: it is never treated as unreachable and retried.
    CHECK_FALSE(IsInstallerRevocationUnreachable(kInstallerTrustRevoked));
}

TEST_CASE("only a lookup that could not be done counts as revocation-unreachable") {
    CHECK(IsInstallerRevocationUnreachable(kInstallerTrustRevocationFailure));
    CHECK(IsInstallerRevocationUnreachable(kInstallerTrustRevocationOffline));
    CHECK(IsInstallerRevocationUnreachable(kInstallerTrustNoRevocationCheck));
    CHECK_FALSE(IsInstallerRevocationUnreachable(kInstallerTrustOk));
    CHECK_FALSE(IsInstallerRevocationUnreachable(kInstallerTrustNoSignature));
    CHECK_FALSE(IsInstallerRevocationUnreachable(kInstallerTrustBadDigest));
    CHECK_FALSE(IsInstallerRevocationUnreachable(kInstallerTrustUntrustedRoot));
    CHECK_FALSE(IsInstallerRevocationUnreachable(kInstallerTrustExplicitDistrust));
}

TEST_CASE("the installer must be signed by the publisher of the running application" *
          doctest::test_suite("[high-risk]")) {
    const std::string publisher = "CN=Example Publisher, O=Example Publisher, L=City, C=GR";
    std::string error;

    CHECK(InstallerPublisherAccepted(publisher, /*runningAppSigned=*/true, publisher, error));
    CHECK(error.empty());

    // A valid signature from anyone else: the chain check alone would have let this run.
    CHECK_FALSE(InstallerPublisherAccepted("CN=Somebody Else, O=Somebody Else, C=US", true, publisher, error));
    CHECK(error.find("not signed by the publisher") != std::string::npos);
    // A lookalike is not a match: the whole subject is compared, exactly.
    CHECK_FALSE(InstallerPublisherAccepted("CN=Example Publisher, O=Other, L=City, C=GR", true, publisher, error));
    CHECK_FALSE(InstallerPublisherAccepted("CN=Example Publisher", true, publisher, error));
    CHECK_FALSE(
        InstallerPublisherAccepted("cn=example publisher, o=example publisher, l=city, c=gr", true, publisher, error));
    // No signer subject could be read from the installer.
    CHECK_FALSE(InstallerPublisherAccepted("", true, publisher, error));
    // Both empty must not count as "equal".
    CHECK_FALSE(InstallerPublisherAccepted("", true, "", error));

    // A build that is not itself signed has nothing to compare with: the chain check decides alone.
    CHECK(InstallerPublisherAccepted("CN=Anyone", /*runningAppSigned=*/false, "", error));
    CHECK(error.empty());
}

TEST_CASE("InstallerRefusal needs both a trusted signature and the running application's publisher") {
    const std::string publisher = "CN=Example Publisher, O=Example Publisher, L=City, C=GR";
    const std::string other = "CN=Somebody Else, O=Somebody Else, C=US";

    CHECK(InstallerRefusal(kInstallerTrustOk, publisher, /*runningAppSigned=*/true, publisher).empty());

    // Trusted, but another publisher's.
    CHECK(InstallerRefusal(kInstallerTrustOk, other, true, publisher).find("not signed by the publisher") !=
          std::string::npos);
    CHECK(InstallerRefusal(kInstallerTrustOk, "", true, publisher).find("not signed by the publisher") !=
          std::string::npos);

    // The right name does not make up for a signature that failed, and the reason is the signature's.
    CHECK(InstallerRefusal(kInstallerTrustUntrustedRoot, publisher, true, publisher).find("trusted root") !=
          std::string::npos);
    CHECK(InstallerRefusal(kInstallerTrustBadDigest, publisher, true, publisher).find("tampered") != std::string::npos);

    // A running build without a signature still needs the installer's signature to be good.
    CHECK(InstallerRefusal(kInstallerTrustOk, other, /*runningAppSigned=*/false, "").empty());
    CHECK(InstallerRefusal(kInstallerTrustNoSignature, "", false, "").find("not code-signed") != std::string::npos);
}

TEST_CASE("the installer is only fetched from the release repository on github.com" *
          doctest::test_suite("[high-risk]")) {
    const std::string repo = "alexandrosk0/Smatchet";
    CHECK(IsTrustedInstallerDownloadUrl(
        "https://github.com/alexandrosk0/Smatchet/releases/download/v0.7.0/Smatchet-0.7.0-windows-setup.exe", repo));
    // GitHub treats owner and repository names without regard to case.
    CHECK(IsTrustedInstallerDownloadUrl(
        "https://GitHub.com/AlexandrosK0/smatchet/releases/download/v0.7.0/x-windows-setup.exe", repo));

    const char* const refused[] = {
        // Another host, a lookalike host, a subdomain, user info, a port.
        "https://evil.example.com/alexandrosk0/Smatchet/releases/download/v1/x-windows-setup.exe",
        "https://github.com.evil.example/alexandrosk0/Smatchet/releases/download/v1/x-windows-setup.exe",
        "https://raw.github.com/alexandrosk0/Smatchet/releases/download/v1/x-windows-setup.exe",
        "https://github.com@evil.example/alexandrosk0/Smatchet/releases/download/v1/x-windows-setup.exe",
        "https://evil.example@github.com/alexandrosk0/Smatchet/releases/download/v1/x-windows-setup.exe",
        "https://github.com:8443/alexandrosk0/Smatchet/releases/download/v1/x-windows-setup.exe",
        // Not https.
        "http://github.com/alexandrosk0/Smatchet/releases/download/v1/x-windows-setup.exe",
        "file:///C:/Users/Public/x-windows-setup.exe",
        "HTTPS://github.com/alexandrosk0/Smatchet/releases/download/v1/x-windows-setup.exe",
        // Another repository, or a path that climbs to one.
        "https://github.com/someone/else/releases/download/v1/x-windows-setup.exe",
        "https://github.com/alexandrosk0/Smatchet-evil/releases/download/v1/x-windows-setup.exe",
        "https://github.com/alexandrosk0/Smatchet/releases/download/../../../../someone/else/x-windows-setup.exe",
        "https://github.com/alexandrosk0/Smatchet/releases/download/v1/../x-windows-setup.exe",
        "https://github.com/alexandrosk0/Smatchet/releases/download/%2e%2e/x-windows-setup.exe",
        "https://github.com/alexandrosk0/Smatchet/releases/download/v1%2Fx/x-windows-setup.exe",
        "https://github.com/alexandrosk0/Smatchet/releases/download/v1/a/x-windows-setup.exe",
        "https://github.com/alexandrosk0/Smatchet/releases/download//x-windows-setup.exe",
        "https://github.com/alexandrosk0/Smatchet/releases/download/v1/",
        "https://github.com/alexandrosk0/Smatchet/archive/refs/heads/x-windows-setup.exe",
        // Malformed.
        "https://github.com\\alexandrosk0/Smatchet/releases/download/v1/x-windows-setup.exe",
        "https://github.com/alexandrosk0/Smatchet/releases/download/v1/x windows-setup.exe", "https://", "",
        "github.com/alexandrosk0/Smatchet/releases/download/v1/x-windows-setup.exe"};
    for (const char* url : refused) {
        CAPTURE(url);
        CHECK_FALSE(IsTrustedInstallerDownloadUrl(url, repo));
    }
    // A repository setting that is not "owner/name" trusts nothing.
    const std::string good = "https://github.com/alexandrosk0/Smatchet/releases/download/v1/x-windows-setup.exe";
    CHECK_FALSE(IsTrustedInstallerDownloadUrl(good, ""));
    CHECK_FALSE(IsTrustedInstallerDownloadUrl(good, "alexandrosk0"));
    CHECK_FALSE(IsTrustedInstallerDownloadUrl(good, "/Smatchet"));
    CHECK_FALSE(IsTrustedInstallerDownloadUrl(good, "alexandrosk0/"));
    CHECK_FALSE(IsTrustedInstallerDownloadUrl(good, "alexandrosk0/Smatchet/releases"));
}

TEST_CASE("a download that was redirected away from GitHub's release hosts is refused") {
    CHECK(IsTrustedInstallerFinalUrl("https://github.com/alexandrosk0/Smatchet/releases/download/v1/x.exe"));
    CHECK(
        IsTrustedInstallerFinalUrl("https://objects.githubusercontent.com/github-production-release-asset/1/2?sig=3"));
    CHECK(IsTrustedInstallerFinalUrl("https://release-assets.githubusercontent.com/github-production-release-asset/1"));
    CHECK_FALSE(IsTrustedInstallerFinalUrl("http://objects.githubusercontent.com/x")); // downgraded to cleartext
    CHECK_FALSE(IsTrustedInstallerFinalUrl("https://evil.example.com/x.exe"));
    CHECK_FALSE(IsTrustedInstallerFinalUrl("https://objects.githubusercontent.com.evil.example/x.exe"));
    CHECK_FALSE(IsTrustedInstallerFinalUrl("https://user@objects.githubusercontent.com/x.exe"));
    CHECK_FALSE(IsTrustedInstallerFinalUrl("https://raw.githubusercontent.com/x/y/z.exe")); // repository content
    CHECK_FALSE(IsTrustedInstallerFinalUrl(""));
}

TEST_CASE("the strict https splitter lower-cases the host and keeps only the path") {
    std::string host;
    std::string path;
    REQUIRE(SplitStrictHttpsUrl("https://Example.COM/a/B?x=1#frag", host, path));
    CHECK(host == "example.com");
    CHECK(path == "/a/B");
    REQUIRE(SplitStrictHttpsUrl("https://example.com", host, path));
    CHECK(path.empty());
    REQUIRE(SplitStrictHttpsUrl("https://example.com?x=1", host, path));
    CHECK(path.empty());
    CHECK_FALSE(SplitStrictHttpsUrl("https://.example.com/", host, path));
    CHECK_FALSE(SplitStrictHttpsUrl("https://example.com./", host, path));
    CHECK_FALSE(SplitStrictHttpsUrl("https://exa_mple.com/", host, path));
    CHECK_FALSE(SplitStrictHttpsUrl("https://[::1]/", host, path));
    CHECK_FALSE(SplitStrictHttpsUrl("https://example.com/a\tb", host, path));
    CHECK(kMaxInstallerBytes == 512u * 1024u * 1024u);
}

// Which `cmd` calls carry the saved MCP token (CliMcpTokenPolicy.h). A program that holds the default port, or a
// machine named by mistake, must not receive it.

#include "CliMcpTokenPolicy.h"

#include <doctest/doctest.h>

#include <string>

using smatchet::cli::DecideMcpToken;
using smatchet::cli::McpConnectHost;
using smatchet::cli::McpEndpoint;
using smatchet::cli::McpPortSource;
using smatchet::cli::McpTokenDecision;
using smatchet::cli::McpWithheldTokenHint;

namespace {
McpEndpoint At(const char* host, McpPortSource source) {
    McpEndpoint endpoint;
    endpoint.host = host;
    endpoint.port = 42360;
    endpoint.portSource = source;
    return endpoint;
}
} // namespace

TEST_CASE("cmd keeps the MCP token from whoever holds the default port") {
    CHECK(DecideMcpToken(At("127.0.0.1", McpPortSource::Default), false) == McpTokenDecision::WithheldUnverifiedPort);
    CHECK(DecideMcpToken(At("localhost", McpPortSource::Default), false) == McpTokenDecision::WithheldUnverifiedPort);
}

TEST_CASE("cmd sends the MCP token to the recorded instance and to a port the user named") {
    CHECK(DecideMcpToken(At("127.0.0.1", McpPortSource::InstanceRecord), false) == McpTokenDecision::Send);
    CHECK(DecideMcpToken(At("127.0.0.1", McpPortSource::Named), false) == McpTokenDecision::Send);
    CHECK(DecideMcpToken(At("LocalHost", McpPortSource::Named), false) == McpTokenDecision::Send);
}

TEST_CASE("cmd keeps the MCP token on this machine whatever chose the port") {
    for (const char* host : {"192.168.1.20", "example.com", "127.0.0.1.example.com", "localhost.example.com", "::1",
                             "127.0.0.2", " 127.0.0.1", ""}) {
        CAPTURE(host);
        CHECK(DecideMcpToken(At(host, McpPortSource::Named), false) == McpTokenDecision::WithheldOtherHost);
        CHECK(DecideMcpToken(At(host, McpPortSource::InstanceRecord), false) == McpTokenDecision::WithheldOtherHost);
        CHECK(DecideMcpToken(At(host, McpPortSource::Default), false) == McpTokenDecision::WithheldOtherHost);
    }
}

TEST_CASE("--mcp-send-token sends the MCP token wherever the call goes") {
    CHECK(DecideMcpToken(At("192.168.1.20", McpPortSource::Named), true) == McpTokenDecision::Send);
    CHECK(DecideMcpToken(At("127.0.0.1", McpPortSource::Default), true) == McpTokenDecision::Send);
}

TEST_CASE("localhost connects to the address the app listens on") {
    CHECK(McpConnectHost("localhost") == "127.0.0.1");
    CHECK(McpConnectHost("LOCALHOST") == "127.0.0.1");
    CHECK(McpConnectHost("127.0.0.1") == "127.0.0.1");
    CHECK(McpConnectHost("example.com") == "example.com");
}

TEST_CASE("a withheld MCP token names the flag that sends it") {
    CHECK(std::string(McpWithheldTokenHint(McpTokenDecision::Send)).empty());
    CHECK(std::string(McpWithheldTokenHint(McpTokenDecision::WithheldUnverifiedPort)).find("--mcp-port") !=
          std::string::npos);
    CHECK(std::string(McpWithheldTokenHint(McpTokenDecision::WithheldOtherHost)).find("--mcp-send-token") !=
          std::string::npos);
}

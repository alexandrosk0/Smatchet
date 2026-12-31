#pragma once

// The --spawn parent's side of the check in SpawnReadyProofPure.h. The parent chose the child's port before the
// child bound it, so whatever answers there is unknown until it proves that it holds the one-time token.
// SpawnedChildClient is the only way the parent talks to that port: it sends the token with a request only after
// the listener on that same connection has proved itself, and never as a default header.

#include "Json/BoundedJsonParse.h"
#include "SecureRandom.h"
#include "SpawnReadyProofPure.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <string>
#include <thread>
#include <utility>

namespace smatchet {
namespace cli {

enum class SpawnProof {
    Proven,   ///< the listener on this connection holds the token: it is the child
    NoAnswer, ///< nothing answered (the child may still be starting)
    Unproven, ///< something took the connection and gave no usable answer in time: a stranger, or a child in trouble
    Stranger, ///< something answered and did not prove it: not the child, or a child that is not serving
};

/// Why the child has to be stopped when its port could not be asked to quit, or empty when it is left alone.
/// A program that answers in the child's place was sent nothing, so the child was never asked to end; one that
/// gave no answer is treated as a child that does not answer.
inline std::string SpawnQuitRefusalFor(SpawnProof proof) {
    return proof == SpawnProof::Stranger ? "its port is not answered by the ephemeral instance" : std::string();
}

class SpawnedChildClient {
  public:
    SpawnedChildClient(const std::string& host, int port, std::string token)
        : client_(host, port), port_(port), token_(std::move(token)) {
        client_.set_keep_alive(true);
    }

    /// For timeouts only. Never give this client a default header that carries the token.
    httplib::Client& Http() { return client_; }

    /// Asks the listener to prove that it is the child, on the connection the next request will use.
    SpawnProof Prove() {
        const std::string nonce = SecureRandomHex(smatchet::spawn::kSpawnNonceHexChars / 2);
        if (token_.empty() || !smatchet::spawn::IsSpawnNonce(nonce)) {
            return SpawnProof::Stranger; // no secret to prove against, or no randomness: trust nothing
        }
        std::string answer;
        // For the whole answer: a listener that drips bytes is cut off.
        client_.set_max_timeout(std::chrono::milliseconds(3000));
        const auto res = client_.Get(std::string(smatchet::spawn::kSpawnReadyPath) + "?nonce=" + nonce,
                                     [&answer](const char* data, size_t length) {
                                         if (answer.size() + length > 1024U) {
                                             return false;
                                         }
                                         answer.append(data, length);
                                         return true;
                                     });
        client_.set_max_timeout(std::chrono::milliseconds(0));
        if (!res) {
            const httplib::Error error = res.error();
            if (error == httplib::Error::Connection || error == httplib::Error::ConnectionTimeout) {
                return SpawnProof::NoAnswer;
            }
            // An answer cut off for its size is an answer, and not the child's.
            return error == httplib::Error::Canceled ? SpawnProof::Stranger : SpawnProof::Unproven;
        }
        if (res->status != 200) {
            // Also the child's own 503 while its server is being replaced: it was not asked, so at quit time the
            // parent stops it, as it does for any other refusal.
            return SpawnProof::Stranger;
        }
        std::string localAddress;
        std::string remoteAddress;
        int localPort = 0;
        if (!Endpoints(localAddress, localPort, remoteAddress)) {
            return SpawnProof::Unproven; // the connection was closed under the answer: nothing is left to bind to
        }
        std::string err;
        const nlohmann::json body = smatchet::json_safe::ParseBounded(answer, err);
        if (!err.empty() || !body.is_object()) {
            return SpawnProof::Stranger;
        }
        const auto it = body.find("proof");
        if (it == body.end() || !it->is_string()) {
            return SpawnProof::Stranger;
        }
        const bool proven = smatchet::spawn::IsSpawnReadyProof(it->get<std::string>(), token_, nonce, remoteAddress,
                                                               port_, localAddress, localPort);
        return proven ? SpawnProof::Proven : SpawnProof::Stranger;
    }

    /// POST /mcp/tools/call with the token, to a listener that has just proved itself on this connection. When it
    /// has not, nothing is sent and the result is a connection error; `proof` says which case it was.
    httplib::Result PostToolCall(const std::string& body, SpawnProof* proof = nullptr) {
        const SpawnProof outcome = Prove();
        if (proof != nullptr) {
            *proof = outcome;
        }
        if (outcome != SpawnProof::Proven) {
            return httplib::Result(nullptr, httplib::Error::Connection);
        }
        const httplib::Headers headers = {{"X-Smatchet-Token", token_}};
        return client_.Post("/mcp/tools/call", headers, body, "application/json");
    }

    /// Both ends of the open connection as this side sees them: its own address and port, and the address it is
    /// connected to (the port must be the one this client was made for). False when no connection is open or it is
    /// not IPv4, which is what the child listens on.
    bool Endpoints(std::string& localAddress, int& localPort, std::string& remoteAddress) const {
        if (client_.is_socket_open() == 0) {
            return false;
        }
        sockaddr_storage local = {};
        sockaddr_storage remote = {};
        socklen_t localLength = static_cast<socklen_t>(sizeof(local));
        socklen_t remoteLength = static_cast<socklen_t>(sizeof(remote));
        if (::getsockname(client_.socket(), reinterpret_cast<sockaddr*>(&local), &localLength) != 0 ||
            ::getpeername(client_.socket(), reinterpret_cast<sockaddr*>(&remote), &remoteLength) != 0) {
            return false;
        }
        int remotePort = 0;
        return Ipv4Text(local, localAddress, localPort) && Ipv4Text(remote, remoteAddress, remotePort) &&
               remotePort == port_;
    }

  private:
    static bool Ipv4Text(const sockaddr_storage& from, std::string& address, int& port) {
        if (from.ss_family != AF_INET) {
            return false;
        }
        const sockaddr_in* in4 = reinterpret_cast<const sockaddr_in*>(&from);
        char text[INET_ADDRSTRLEN] = {};
        if (::inet_ntop(AF_INET, &in4->sin_addr, text, sizeof(text)) == nullptr) {
            return false;
        }
        address = text;
        port = static_cast<int>(ntohs(in4->sin_port));
        return true;
    }

    httplib::Client client_;
    int port_;
    std::string token_;
};

/// How the wait for a spawned child ended.
enum class McpReadyStatus {
    Ready,        ///< the child proved itself and took a call
    Timeout,      ///< nothing answered in time
    AuthRejected, ///< the child proved itself and refused the token (HTTP 401): a real fault, not a slow start
    NotOurChild,  ///< another program is what answers on the port
};

/// Polls until the child's MCP endpoint at host:port takes a call or `timeoutMs` elapses. Every try goes through
/// SpawnedChildClient, so the token reaches only a listener that proved it is the child. Another program on the
/// port (one that answers without the proof, or takes connections and gives no answer) is waited out, in case the child
/// takes the port after it, and reported as NotOurChild if it is still what answers at the end.
inline McpReadyStatus WaitForMcpReady(const std::string& host, int port, int timeoutMs, const std::string& authToken,
                                      std::chrono::milliseconds pause = std::chrono::milliseconds(250)) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    bool strangerAnswered = false;
    while (std::chrono::steady_clock::now() < deadline) {
        SpawnedChildClient cli(host, port, authToken);
        cli.Http().set_connection_timeout(0, 200000); // 200 ms
        cli.Http().set_read_timeout(1, 0);
        nlohmann::json body;
        body["name"] = "app.version";
        body["arguments"] = nlohmann::json::object();
        SpawnProof proof = SpawnProof::NoAnswer;
        const auto res = cli.PostToolCall(body.dump(), &proof);
        strangerAnswered = proof == SpawnProof::Stranger || proof == SpawnProof::Unproven;
        if (res && res->status >= 200 && res->status < 300) {
            return McpReadyStatus::Ready;
        }
        if (res && res->status == 401) {
            return McpReadyStatus::AuthRejected;
        }
        std::this_thread::sleep_for(pause);
    }
    return strangerAnswered ? McpReadyStatus::NotOurChild : McpReadyStatus::Timeout;
}

} // namespace cli
} // namespace smatchet

#define VKM_LOG_CATEGORY "PLATFORM"

#include "vkm_platform/process/local_connection.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <utility>

#if !defined(_WIN32)
    #include <cerrno>
    #include <fcntl.h>
    #include <netinet/in.h>
    #include <netinet/tcp.h>
    #include <sys/socket.h>
    #include <unistd.h>
#endif

#include "vkm_log/assert.h"
#include "vkm_log/logger.h"

#include "vkm_platform/detail/winsock_api.h"

namespace Vkm::Platform {

namespace {

#if defined(_WIN32)
using NativeSocket = SOCKET;

constexpr int SEND_FLAGS = 0;

bool socketsWork() {
    // Never stopped, because a connection may outlive every listener. Winsock ends with the process.
    static const bool s_started = [] {
        WSADATA about;
        const int error = ::WSAStartup(MAKEWORD(2, 2), &about);
        if (error != 0) LOG_ERROR("Winsock would not start (error %d)", error);
        return error == 0;
    }();
    return s_started;
}

void closeSocket(NativeSocket handle) { ::closesocket(handle); }

bool mustWait() { return ::WSAGetLastError() == WSAEWOULDBLOCK; }

std::string lastError() { return "Winsock error " + std::to_string(::WSAGetLastError()); }

NativeSocket openSocket() {
    return ::WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
}

NativeSocket acceptSocket(NativeSocket listener) {
    const NativeSocket handle = ::accept(listener, nullptr, nullptr);
    if (handle != INVALID_SOCKET) ::SetHandleInformation(reinterpret_cast<HANDLE>(handle), HANDLE_FLAG_INHERIT, 0);
    return handle;
}

bool stopWaiting(NativeSocket handle) {
    u_long nonBlocking = 1;
    return ::ioctlsocket(handle, FIONBIO, &nonBlocking) == 0;
}

bool keepPortAlone(NativeSocket handle) {
    // Without it, another program could listen on the same port and be told the word.
    const BOOL alone = TRUE;
    return ::setsockopt(handle, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&alone), sizeof(alone)) == 0;
}
#else
using NativeSocket = int;

constexpr int SEND_FLAGS = MSG_NOSIGNAL;  ///< Writing to a program that is gone gives an error, and not a signal that ends this one.

bool socketsWork() { return true; }

void closeSocket(NativeSocket handle) { ::close(handle); }

bool mustWait() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }

std::string lastError() { return std::strerror(errno); }

NativeSocket openSocket() { return ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP); }

NativeSocket acceptSocket(NativeSocket listener) { return ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC); }

bool stopWaiting(NativeSocket handle) {
    const int flags = ::fcntl(handle, F_GETFL, 0);
    return flags != -1 && ::fcntl(handle, F_SETFL, flags | O_NONBLOCK) == 0;
}

bool keepPortAlone(NativeSocket) { return true; }
#endif

NativeSocket nativeOf(intptr_t handle) { return static_cast<NativeSocket>(handle); }

sockaddr_in thisComputer(uint16_t port) {
    sockaddr_in address{};
    address.sin_family      = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port        = htons(port);
    return address;
}

bool prepareOrClose(NativeSocket handle) {
    // An answer goes out at once, and does not wait to be sent together with the next.
    const int atOnce = 1;
    const bool ready = stopWaiting(handle)
        && ::setsockopt(handle, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&atOnce), sizeof(atOnce)) == 0;
    if (!ready) {
        LOG_WARNING("Could not set up a connection on this computer: %s", lastError().c_str());
        closeSocket(handle);
    }
    return ready;
}

} // namespace

std::unique_ptr<LocalConnection> LocalConnection::connect(uint16_t port, std::string_view word, size_t longestLine) {
    if (!socketsWork()) return nullptr;

    const NativeSocket handle = openSocket();
    if (handle == nativeOf(INVALID)) {
        LOG_ERROR("Could not make a socket: %s", lastError().c_str());
        return nullptr;
    }
    const sockaddr_in listener = thisComputer(port);
    if (::connect(handle, reinterpret_cast<const sockaddr*>(&listener), sizeof(listener)) != 0) {
        closeSocket(handle);
        return nullptr;
    }
    if (!prepareOrClose(handle)) return nullptr;

    std::unique_ptr<LocalConnection> connection(new LocalConnection(static_cast<intptr_t>(handle), longestLine));
    connection->send(word);
    return connection;
}

LocalConnection::LocalConnection(intptr_t handle, size_t longestLine)
    : m_handle(handle)
    , m_longestLine(longestLine)
{}

LocalConnection::~LocalConnection() {
    close();
}

void LocalConnection::send(std::string_view line) {
    VKM_ASSERT(line.find('\n') == std::string_view::npos, "one line is sent at a time, and this text holds a break");
    if (!isOpen()) return;

    m_out += line;
    m_out += '\n';
    sendWaiting();
}

std::optional<std::string> LocalConnection::receive() {
    if (isOpen()) sendWaiting();
    std::optional<std::string> line = takeLine();
    while (!line && isOpen() && readMore()) line = takeLine();
    return line;
}

void LocalConnection::close() {
    if (!isOpen()) return;

    closeSocket(nativeOf(m_handle));
    m_handle = INVALID;
    m_out.clear();
}

void LocalConnection::sendWaiting() {
    size_t sent = 0;
    while (sent < m_out.size()) {
        // The size is an int on Windows.
        const size_t size  = std::min<size_t>(m_out.size() - sent, std::numeric_limits<int>::max());
        const auto written = ::send(nativeOf(m_handle), m_out.data() + sent, static_cast<int>(size), SEND_FLAGS);
        if (written < 0) {
            if (mustWait()) break;
            close();
            return;
        }
        sent += static_cast<size_t>(written);
    }
    m_out.erase(0, sent);
}

bool LocalConnection::readMore() {
    std::array<char, 16 * 1024> buffer;
    const auto read = ::recv(nativeOf(m_handle), buffer.data(), static_cast<int>(buffer.size()), 0);
    if (read < 0 && mustWait()) return false;
    if (read <= 0) {
        close();
        return false;
    }
    m_in.append(buffer.data(), static_cast<size_t>(read));
    return true;
}

std::optional<std::string> LocalConnection::takeLine() {
    const size_t end = m_in.find('\n', m_searched);
    m_searched = m_in.size();
    if (std::min(end, m_in.size()) > m_longestLine) {
        LOG_WARNING("Hanging up on a program that sent a line of more than %zu bytes", m_longestLine);
        m_in.clear();
        m_searched = 0;
        close();
        return std::nullopt;
    }
    if (end == std::string::npos) return std::nullopt;

    std::string line = m_in.substr(0, end);
    m_in.erase(0, end + 1);
    m_searched = 0;
    return line;
}

LocalListener::LocalListener(std::string word, size_t longestLine)
    : m_word(std::move(word))
    , m_longestLine(longestLine)
{
    VKM_ASSERT(!m_word.empty(), "a listener without a word lets every program on this computer in");
    if (m_word.empty() || !socketsWork()) return;

    const NativeSocket handle = openSocket();
    if (handle == nativeOf(LocalConnection::INVALID)) {
        LOG_ERROR("Could not make a socket to listen on: %s", lastError().c_str());
        return;
    }
    sockaddr_in address = thisComputer(0);
    socklen_t size = sizeof(address);
    const bool listens = keepPortAlone(handle)
        && ::bind(handle, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0
        && ::listen(handle, SOMAXCONN) == 0
        && ::getsockname(handle, reinterpret_cast<sockaddr*>(&address), &size) == 0
        && stopWaiting(handle);
    if (!listens) {
        LOG_ERROR("Could not listen for programs on this computer: %s", lastError().c_str());
        closeSocket(handle);
        return;
    }
    m_handle = static_cast<intptr_t>(handle);
    m_port   = ntohs(address.sin_port);
}

LocalListener::~LocalListener() {
    if (isListening()) closeSocket(nativeOf(m_handle));
}

std::unique_ptr<LocalConnection> LocalListener::accept() {
    if (!isListening()) return nullptr;

    takeCallers();
    const auto now = std::chrono::steady_clock::now();
    for (auto silent = m_silent.begin(); silent != m_silent.end();) {
        const std::optional<std::string> said = silent->connection->receive();
        if (said == m_word) {
            std::unique_ptr<LocalConnection> connection = std::move(silent->connection);
            m_silent.erase(silent);
            return connection;
        }
        const bool waits = !said && silent->connection->isOpen() && now - silent->since < WORD_WAIT;
        if (!waits) LOG_WARNING("Hanging up on a program that called and did not say the word");
        silent = waits ? silent + 1 : m_silent.erase(silent);
    }
    return nullptr;
}

void LocalListener::takeCallers() {
    while (m_silent.size() < MOST_SILENT) {
        const NativeSocket handle = acceptSocket(nativeOf(m_handle));
        if (handle == nativeOf(LocalConnection::INVALID)) return;
        if (!prepareOrClose(handle)) continue;

        std::unique_ptr<LocalConnection> connection(new LocalConnection(static_cast<intptr_t>(handle), m_longestLine));
        m_silent.push_back({std::move(connection), std::chrono::steady_clock::now()});
    }
}

} // namespace Vkm::Platform

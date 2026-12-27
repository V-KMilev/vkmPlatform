#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Vkm::Platform {

/**
 * @brief A connection between two programs on this computer, which carries lines of text both ways.
 *
 * send() and receive() never wait for the other side, so a program can call them from its frame. Call it from one thread at a time.
 */
class LocalConnection {
    public:
        /**
         * @brief Connect to a LocalListener, and say its word.
         *
         * It waits until the system has connected the two, or knows that nobody listens. A word that the listener does not take shows later, as a connection that is closed.
         *
         * @param port        The listener's port().
         * @param word        The word that the listener was made with.
         * @param longestLine How many bytes a line that comes in may have. A longer one closes the connection.
         * @return The connection, or null when nobody listens there, which is not logged.
         */
        static std::unique_ptr<LocalConnection> connect(uint16_t port, std::string_view word, size_t longestLine);
        ~LocalConnection();

        LocalConnection(const LocalConnection& other) = delete;
        LocalConnection& operator=(const LocalConnection& other) = delete;

        LocalConnection(LocalConnection && other) = delete;
        LocalConnection& operator=(LocalConnection && other) = delete;

    public:
        /**
         * @brief Send one line.
         *
         * What the system does not take at once waits here, and goes out in later calls of receive().
         *
         * @param line Its text, with no line break in it and none at its end.
         */
        void send(std::string_view line);

        /**
         * @brief Take the next line that came in.
         *
         * Call it in every frame until it gives none, also when no line is expected: it sends on what still waits, and finds out that the other side is gone.
         *
         * @return The line without its break, or none when no whole line has come. Lines that came before the other side closed are still given, unless a line of this side could not be sent any more.
         */
        std::optional<std::string> receive();

        /// Close the connection. A line that still waits to be sent is dropped.
        void close();

        /// Whether neither side has closed the connection, as far as send() and receive() have seen.
        bool isOpen() const { return m_handle != INVALID; }

    private:
        friend class LocalListener;

        static constexpr intptr_t INVALID = -1;  ///< Both a bad descriptor and Windows' INVALID_SOCKET are -1.

    private:
        LocalConnection(intptr_t handle, size_t longestLine);

        /// Hand the system as much of m_out as it takes.
        void sendWaiting();

        /// Read what has come, a buffer full at most. False when nothing had, or the other side is gone.
        bool readMore();

        /// Take the first whole line out of m_in, or hang up when it is too long.
        std::optional<std::string> takeLine();

    private:
        intptr_t    m_handle;
        size_t      m_longestLine;
        std::string m_in;            ///< What came in and was not taken yet.
        size_t      m_searched = 0;  ///< How much of m_in is known to hold no line break.
        std::string m_out;           ///< What the system has not taken yet.
};

/**
 * @brief Waits on this computer alone for programs that know a word.
 *
 * It listens on 127.0.0.1, which no other computer reaches. Every program on this one does, a page in a browser too, so a caller must say the word as its first line. One that does not is hung up on. Keep the word where only this user can read it.
 *
 * It listens for as long as it lives, and a program that this process starts does not inherit it. Call it from one thread at a time.
 */
class LocalListener {
    public:
        /**
         * @brief Begin to listen, on a port that the system chooses.
         *
         * A failure is logged.
         *
         * @param word        What a caller must say. At least one character, and no line break.
         * @param longestLine As LocalConnection::connect() takes it, for each connection that accept() gives.
         */
        LocalListener(std::string word, size_t longestLine);
        ~LocalListener();

        LocalListener(const LocalListener& other) = delete;
        LocalListener& operator=(const LocalListener& other) = delete;

        LocalListener(LocalListener && other) = delete;
        LocalListener& operator=(LocalListener && other) = delete;

    public:
        /**
         * @brief Take the next program that has called and said the word.
         *
         * Call it in every frame until it gives none. It never waits.
         *
         * @return Its connection, or null when there is none.
         */
        std::unique_ptr<LocalConnection> accept();

        /// Whether it listens. False only when the constructor failed.
        bool isListening() const { return m_handle != LocalConnection::INVALID; }

        /// The port that it listens on, or 0 when it does not listen.
        uint16_t port() const { return m_port; }

    private:
        static constexpr size_t               MOST_SILENT = 4;  ///< How many callers that have not said the word yet are held at once. The next ones wait in the system's queue.
        static constexpr std::chrono::seconds WORD_WAIT{5};     ///< How long a caller may take to say the word, before it is hung up on.

        /// A caller that has not said the word yet.
        struct Silent {
            std::unique_ptr<LocalConnection>      connection;
            std::chrono::steady_clock::time_point since;
        };

    private:
        /// Take callers from the system while fewer than MOST_SILENT are silent.
        void takeCallers();

    private:
        std::string         m_word;
        size_t              m_longestLine;
        intptr_t            m_handle = LocalConnection::INVALID;
        uint16_t            m_port   = 0;
        std::vector<Silent> m_silent;
};

} // namespace Vkm::Platform

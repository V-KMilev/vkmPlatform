// Tests connections between programs on this computer.

#include <memory>
#include <optional>
#include <string>

#include "vkm_platform/process/local_connection.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

namespace {

using Vkm::Platform::LocalConnection;
using Vkm::Platform::LocalListener;

constexpr size_t LONGEST = 1000;

std::unique_ptr<LocalConnection> call(const LocalListener& listener, const std::string& word) {
    return LocalConnection::connect(listener.port(), word, LONGEST);
}

std::unique_ptr<LocalConnection> answer(LocalListener& listener) {
    std::unique_ptr<LocalConnection> connection;
    WAIT_FOR((connection = listener.accept()) != nullptr);
    return connection;
}

std::string next(LocalConnection& connection) {
    std::optional<std::string> line;
    WAIT_FOR((line = connection.receive()).has_value());
    return *line;
}

bool hungUp(LocalConnection& connection) {
    while (connection.receive()) {}
    return !connection.isOpen();
}

} // namespace

TEST("two programs that share a word send each other lines, in order, whatever their length") {
    LocalListener listener("open sesame", LONGEST);
    REQUIRE(listener.isListening());
    CHECK(listener.accept() == nullptr);

    const auto caller = call(listener, "open sesame");
    REQUIRE(caller != nullptr);
    caller->send("one");
    caller->send("");
    caller->send(std::string(LONGEST, 'x'));
    const auto answered = answer(listener);
    CHECK(next(*answered) == "one");
    CHECK(next(*answered) == "");
    CHECK(next(*answered) == std::string(LONGEST, 'x'));
    CHECK(!answered->receive());
    CHECK(answered->isOpen());

    // More than the system takes at once: the rest goes out as the sender looks for lines of its own.
    const auto reader = LocalConnection::connect(listener.port(), "open sesame", 64 << 20);
    REQUIRE(reader != nullptr);
    const auto sender = answer(listener);
    const std::string picture(32 << 20, 'p');
    sender->send(picture);
    std::optional<std::string> line;
    WAIT_FOR(!sender->receive() && (line = reader->receive()).has_value());
    CHECK(*line == picture);
}

TEST("a program that does not say the word is hung up on, and holds up nobody") {
    LocalListener listener("open sesame", LONGEST);
    const auto silent = call(listener, "x");
    const auto page   = call(listener, "GET / HTTP/1.1");
    const auto close  = call(listener, "open sesame!");
    const auto caller = call(listener, "open sesame");
    REQUIRE(silent != nullptr);
    REQUIRE(page != nullptr);
    REQUIRE(close != nullptr);
    REQUIRE(caller != nullptr);

    caller->send("hello");
    CHECK(next(*answer(listener)) == "hello");
    WAIT_FOR(hungUp(*silent) && hungUp(*page) && hungUp(*close));
    CHECK(Vkm::Test::countInLog("did not say the word") == 3);
}

TEST("a line that is too long closes the connection, and one side sees that the other is gone") {
    LocalListener listener("open sesame", LONGEST);
    const auto caller   = call(listener, "open sesame");
    const auto answered = answer(listener);
    caller->send("the last word");
    caller->send(std::string(LONGEST + 1, 'x'));
    CHECK(next(*answered) == "the last word");
    WAIT_FOR(hungUp(*answered));
    CHECK(Vkm::Test::countInLog("a line of more than 1000 bytes") == 1);
    WAIT_FOR(hungUp(*caller));

    // What was sent before the other side closed still arrives.
    const auto second = call(listener, "open sesame");
    const auto taken  = answer(listener);
    second->send("goodbye");
    second->close();
    CHECK(!second->isOpen());
    second->send("nobody hears this");
    CHECK(next(*taken) == "goodbye");
    WAIT_FOR(hungUp(*taken));

    // Nobody listens once the listener is gone.
    uint16_t port = 0;
    {
        const LocalListener brief("open sesame", LONGEST);
        port = brief.port();
    }
    CHECK(LocalConnection::connect(port, "open sesame", LONGEST) == nullptr);
}

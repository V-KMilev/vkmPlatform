// What the keys, buttons, pointer and wheel did between two polls.

#include <cstddef>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

#include "vkm_log/assert.h"

#include "vkm_platform/input/input_state.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

using Vkm::Platform::InputState;
using Vkm::Platform::Key;
using Vkm::Platform::MouseButton;

namespace {

bool anythingDown(const InputState& input) {
    // Where a control past the last would land, were it not refused.
    for (size_t at = 0; at < static_cast<size_t>(Key::Count); ++at) {
        const auto key = static_cast<Key>(at);
        if (input.isKeyPressed(key) || input.wasKeyStruck(key) || input.wasKeyTyped(key)) return true;
    }
    for (size_t at = 0; at < static_cast<size_t>(MouseButton::Count); ++at) {
        const auto button = static_cast<MouseButton>(at);
        if (input.isButtonPressed(button) || input.wasButtonStruck(button)) return true;
    }
    return false;
}

} // namespace

TEST("a key that goes down is struck, one held and repeating is typed and not struck, and one let go and pressed again in a poll is restruck") {
    InputState input;
    input.setKey(Key::W, true);
    CHECK(input.isKeyPressed(Key::W));
    CHECK(input.wasKeyStruck(Key::W));
    CHECK(input.wasKeyTyped(Key::W));
    CHECK(!input.wasKeyRestruck(Key::W));

    // Held into the next poll, then repeating.
    input.endFrame();
    CHECK(input.isKeyPressed(Key::W));
    CHECK(!input.wasKeyStruck(Key::W));
    input.setKey(Key::W, true);
    CHECK(!input.wasKeyStruck(Key::W));
    CHECK(input.wasKeyTyped(Key::W));

    // Let go and pressed again before the next poll: a fresh press of a key that was held.
    input.endFrame();
    input.setKey(Key::W, false);
    input.setKey(Key::W, true);
    CHECK(input.wasKeyStruck(Key::W));
    CHECK(input.wasKeyRestruck(Key::W));

    input.endFrame();
    input.setKey(Key::W, false);
    CHECK(!input.isKeyPressed(Key::W));
    CHECK(!input.wasKeyStruck(Key::W));
    CHECK(!input.wasKeyTyped(Key::W));
    CHECK(!input.isKeyPressed(Key::A));
}

TEST("a mouse button that goes down is struck, one held is not, and one let go and pressed again in a poll is restruck") {
    InputState input;
    input.setButton(MouseButton::Left, true);
    CHECK(input.isButtonPressed(MouseButton::Left));
    CHECK(input.wasButtonStruck(MouseButton::Left));
    CHECK(!input.wasButtonRestruck(MouseButton::Left));

    input.endFrame();
    CHECK(input.isButtonPressed(MouseButton::Left));
    CHECK(!input.wasButtonStruck(MouseButton::Left));

    input.setButton(MouseButton::Left, false);
    input.setButton(MouseButton::Left, true);
    CHECK(input.wasButtonStruck(MouseButton::Left));
    CHECK(input.wasButtonRestruck(MouseButton::Left));
    CHECK(!input.isButtonPressed(MouseButton::Right));
}

TEST("typed text arrives in order and is gone once the frame ends") {
    InputState input;
    for (const char32_t c : std::u32string(U"h\u00e9\U0001F600!")) input.addText(c);
    CHECK(input.text() == std::u32string(U"h\u00e9\U0001F600!"));
    input.endFrame();
    CHECK(input.text().empty());
}

TEST("moveTo adds each step to the frame's, warpTo moves without one, and the frame's end starts the next at none") {
    InputState input;
    input.moveTo(100.0, 50.0);
    input.endFrame();
    input.moveTo(110.0, 45.0);
    CHECK(input.x() == 110.0);
    CHECK(input.deltaX() == 10.0);
    CHECK(input.deltaY() == -5.0);

    // Moved by the window, not the user: the next step measures from there.
    input.warpTo(400.0, 300.0);
    CHECK(input.x() == 400.0);
    CHECK(input.y() == 300.0);
    CHECK(input.deltaX() == 10.0);
    input.moveTo(403.0, 302.0);
    CHECK(input.deltaX() == 13.0);
    CHECK(input.deltaY() == -3.0);

    input.endFrame();
    CHECK(input.deltaX() == 0.0);
    CHECK(input.deltaY() == 0.0);
    CHECK(input.x() == 403.0);
}

TEST("scroll adds up within a frame, and the frame's end clears it") {
    InputState input;
    input.addScroll(1.0);
    input.addScroll(0.5);
    input.addScroll(-2.0);
    CHECK(input.scroll() == -0.5);
    input.endFrame();
    CHECK(input.scroll() == 0.0);
}

TEST("files dropped in a frame are listed in order until the frame ends") {
    InputState input;
    input.addDroppedFile("first.png");
    input.addDroppedFile("second.glb");
    CHECK(input.droppedFiles() == std::vector<std::string>{"first.png", "second.glb"});
    input.endFrame();
    CHECK(input.droppedFiles().empty());
}

TEST("a key or button past the last stops the program, or without asserts is ignored and said") {
    // Each call that takes a control, in a child of its own, as the first assert ends one.
    const std::function<void(InputState&)> calls[] = {
        [](InputState& input) {
            input.setKey(Key::Count, true);
            if (anythingDown(input)) std::exit(1);
        },
        [](InputState& input) { static_cast<void>(input.isKeyPressed(Key::Count)); },
        [](InputState& input) { static_cast<void>(input.wasKeyStruck(Key::Count)); },
        [](InputState& input) { static_cast<void>(input.wasKeyRestruck(Key::Count)); },
        [](InputState& input) { static_cast<void>(input.wasKeyTyped(Key::Count)); },
        [](InputState& input) {
            input.setButton(MouseButton::Count, true);
            if (anythingDown(input)) std::exit(1);
        },
        [](InputState& input) { static_cast<void>(input.isButtonPressed(MouseButton::Count)); },
        [](InputState& input) { static_cast<void>(input.wasButtonStruck(MouseButton::Count)); },
        [](InputState& input) { static_cast<void>(input.wasButtonRestruck(MouseButton::Count)); },
    };
    using Vkm::Test::Ended;
    const Ended expected = Vkm::Log::ASSERTS ? Ended::Stopped : Ended::Returned;
    int wrong = 0;
    for (const auto& call : calls) {
        const Ended ended = Vkm::Test::inChild([&] {
            InputState input;
            call(input);
        });
        wrong += ended != expected;
    }
    CHECK(wrong == 0);
    if (!Vkm::Log::ASSERTS) {
        const std::string keys    = std::to_string(static_cast<size_t>(Key::Count));
        const std::string buttons = std::to_string(static_cast<size_t>(MouseButton::Count));
        CHECK(Vkm::Test::countInLog("no key is numbered " + keys) == 5);
        CHECK(Vkm::Test::countInLog("no button is numbered " + buttons) == 4);
    }
}

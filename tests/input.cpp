// Tests what InputState says the keys, buttons, pointer and wheel did between two polls.

#include <string>
#include <vector>

#include "vkm_log/assert.h"

#include "vkm_platform/input/input_state.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

using Vkm::Platform::InputState;
using Vkm::Platform::Key;
using Vkm::Platform::MouseButton;

TEST("a key counts as struck only when it goes down, not while it is held and repeats") {
    InputState input;
    input.setKey(Key::W, true);
    CHECK(input.isKeyPressed(Key::W));
    CHECK(input.wasKeyStruck(Key::W));
    CHECK(input.wasKeyTyped(Key::W));
    CHECK(!input.wasKeyRestruck(Key::W));

    // The key is held into the next frame and then repeats.
    input.endFrame();
    CHECK(input.isKeyPressed(Key::W));
    CHECK(!input.wasKeyStruck(Key::W));
    input.setKey(Key::W, true);
    CHECK(!input.wasKeyStruck(Key::W));
    CHECK(input.wasKeyTyped(Key::W));

    // The key is let go and pressed again before the next poll.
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

TEST("a mouse button counts as struck only when it goes down, not while it is held") {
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

TEST("typed text is kept in order until the frame ends") {
    InputState input;
    for (const char32_t c : std::u32string(U"h\u00e9\U0001F600!")) input.addText(c);
    CHECK(input.text() == std::u32string(U"h\u00e9\U0001F600!"));
    input.endFrame();
    CHECK(input.text().empty());
}

TEST("the pointer's steps add up within a frame, and a jump by warpTo() is not one of them") {
    InputState input;
    input.moveTo(100.0, 50.0);
    input.endFrame();
    input.moveTo(110.0, 45.0);
    CHECK(input.x() == 110.0);
    CHECK(input.deltaX() == 10.0);
    CHECK(input.deltaY() == -5.0);

    // The window moved the cursor, so the next step is measured from there.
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

TEST("the wheel's steps add up within a frame and start again at zero in the next") {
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

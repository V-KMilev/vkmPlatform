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

TEST("a key or a mouse button counts as struck only when it goes down, not while it is held") {
    InputState input;
    input.setKey(Key::W, true);
    input.setButton(MouseButton::Left, true);
    CHECK(input.isKeyPressed(Key::W));
    CHECK(input.wasKeyStruck(Key::W));
    CHECK(input.wasKeyTyped(Key::W));
    CHECK(!input.wasKeyRestruck(Key::W));
    CHECK(input.isButtonPressed(MouseButton::Left));
    CHECK(input.wasButtonStruck(MouseButton::Left));
    CHECK(!input.wasButtonRestruck(MouseButton::Left));

    // Both are held into the next frame, and the key then repeats.
    input.endFrame();
    CHECK(input.isKeyPressed(Key::W));
    CHECK(!input.wasKeyStruck(Key::W));
    CHECK(input.isButtonPressed(MouseButton::Left));
    CHECK(!input.wasButtonStruck(MouseButton::Left));
    input.setKey(Key::W, true);
    CHECK(!input.wasKeyStruck(Key::W));
    CHECK(input.wasKeyTyped(Key::W));

    // Both are let go and pressed again before the next poll.
    input.endFrame();
    input.setKey(Key::W, false);
    input.setKey(Key::W, true);
    input.setButton(MouseButton::Left, false);
    input.setButton(MouseButton::Left, true);
    CHECK(input.wasKeyStruck(Key::W));
    CHECK(input.wasKeyRestruck(Key::W));
    CHECK(input.wasButtonStruck(MouseButton::Left));
    CHECK(input.wasButtonRestruck(MouseButton::Left));

    input.endFrame();
    input.setKey(Key::W, false);
    CHECK(!input.isKeyPressed(Key::W));
    CHECK(!input.wasKeyStruck(Key::W));
    CHECK(!input.wasKeyTyped(Key::W));
    CHECK(!input.isKeyPressed(Key::A));
    CHECK(!input.isButtonPressed(MouseButton::Right));
}

TEST("what is typed, scrolled and dropped in a frame adds up until the frame ends") {
    InputState input;
    for (const char32_t c : std::u32string(U"h\u00e9\U0001F600!")) input.addText(c);
    for (const double steps : {1.0, 0.5, -2.0}) input.addScroll(steps);
    input.addDroppedFile("first.png");
    input.addDroppedFile("second.glb");
    CHECK(input.text() == std::u32string(U"h\u00e9\U0001F600!"));
    CHECK(input.scroll() == -0.5);
    CHECK(input.droppedFiles() == std::vector<std::string>{"first.png", "second.glb"});

    input.endFrame();
    CHECK(input.text().empty());
    CHECK(input.scroll() == 0.0);
    CHECK(input.droppedFiles().empty());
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

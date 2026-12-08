#define VKM_LOG_CATEGORY "INPUT"

#include "vkm_platform/input/input_state.h"

#include <algorithm>
#include <iterator>
#include <utility>

#include "vkm_log/assert.h"

namespace Vkm::Platform {

namespace {

size_t at(Key key) { return static_cast<size_t>(key); }
size_t at(MouseButton button) { return static_cast<size_t>(button); }

bool known(Key key) {
    return VKM_GUARD(key < Key::Count, "no key is numbered %zu", at(key));
}

bool known(MouseButton button) {
    return VKM_GUARD(button < MouseButton::Count, "no button is numbered %zu", at(button));
}

} // namespace

void InputState::setKey(Key key, bool pressed) {
    if (!known(key)) return;
    if (pressed && !m_keyState[at(key)]) m_keyStruck[at(key)] = true;
    if (pressed)                         m_keyTyped[at(key)]  = true;
    m_keyState[at(key)] = pressed;
}

void InputState::addText(char32_t codepoint) {
    m_text.push_back(codepoint);
}

bool InputState::isKeyPressed(Key key) const {
    return known(key) && m_keyState[at(key)];
}

bool InputState::wasKeyStruck(Key key) const {
    return known(key) && m_keyStruck[at(key)];
}

bool InputState::wasKeyRestruck(Key key) const {
    return known(key) && m_keyStruck[at(key)] && m_keyHeld[at(key)];
}

bool InputState::wasKeyTyped(Key key) const {
    return known(key) && m_keyTyped[at(key)];
}

void InputState::moveTo(double x, double y) {
    m_deltaX += x - m_x;
    m_deltaY += y - m_y;
    m_x      = x;
    m_y      = y;
}

void InputState::warpTo(double x, double y) {
    m_x = x;
    m_y = y;
}

void InputState::setButton(MouseButton button, bool pressed) {
    if (!known(button)) return;
    if (pressed && !m_buttonState[at(button)]) m_buttonStruck[at(button)] = true;
    m_buttonState[at(button)] = pressed;
}

bool InputState::wasButtonRestruck(MouseButton button) const {
    return known(button) && m_buttonStruck[at(button)] && m_buttonHeld[at(button)];
}

bool InputState::isButtonPressed(MouseButton button) const {
    return known(button) && m_buttonState[at(button)];
}

bool InputState::wasButtonStruck(MouseButton button) const {
    return known(button) && m_buttonStruck[at(button)];
}

void InputState::addScroll(double yOffset) {
    m_scrollY += yOffset;
}

void InputState::addDroppedFile(std::string path) {
    m_dropped.push_back(std::move(path));
}

void InputState::endFrame() {
    std::fill(std::begin(m_keyStruck), std::end(m_keyStruck), false);
    std::fill(std::begin(m_keyTyped), std::end(m_keyTyped), false);
    std::fill(std::begin(m_buttonStruck), std::end(m_buttonStruck), false);
    std::copy(std::begin(m_keyState), std::end(m_keyState), std::begin(m_keyHeld));
    std::copy(std::begin(m_buttonState), std::end(m_buttonState), std::begin(m_buttonHeld));
    m_text.clear();
    m_deltaX  = 0.0;
    m_deltaY  = 0.0;
    m_scrollY = 0.0;
    m_dropped.clear();
}

} // namespace Vkm::Platform

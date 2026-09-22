#include "MindPalaceActivity.h"

#include <GfxRenderer.h>
#include <HalDisplay.h>

#include "fontIds.h"

void MindPalaceActivity::onEnter() {
  Activity::onEnter();

  const auto width = renderer.getScreenWidth();
  const auto height = renderer.getScreenHeight();
  const auto lineHeight = renderer.getLineHeight(UI_10_FONT_ID);

  renderer.clearScreen();
  renderer.drawCenteredText(UI_10_FONT_ID, height / 2 - lineHeight / 2 - lineHeight, "Mind Palace", true);
  renderer.drawCenteredText(UI_10_FONT_ID, height / 2 - lineHeight / 2, "Test", true);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);

  LOG_DBG("MIND", "Mind Palace opened");
}

void MindPalaceActivity::loop() {
  // Back or Confirm returns to Home
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
      mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    Activity::finish();
  }
}
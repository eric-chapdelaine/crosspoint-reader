#pragma once

#include "activities/Activity.h"

/**
 * Mind Palace — proof-of-concept activity.
 *
 * Placeholder for the user's note-taking / personal-knowledge-store feature
 * (see ~/agent-context/projects/expand-xteink.md). Currently only renders a
 * "Test" page so we can prove the firmware modification + flash pipeline.
 */
class MindPalaceActivity final : public Activity {
 public:
  explicit MindPalaceActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("MindPalace", renderer, mappedInput) {}

  void onEnter() override;
  void loop() override;
};
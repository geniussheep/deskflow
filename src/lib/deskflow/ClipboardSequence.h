/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <cstdint>

namespace deskflow {

class ClipboardSequence
{
public:
  void reset(uint32_t sequence)
  {
    m_sequence = sequence;
  }

  // Notify once for each new local generation, not just for the first
  // change after a remote write. A remote write must never echo back.
  bool observe(uint32_t sequence, bool writtenByDeskflow)
  {
    if (sequence == 0 || sequence == m_sequence) {
      return false;
    }
    m_sequence = sequence;
    return !writtenByDeskflow;
  }

private:
  uint32_t m_sequence = 0;
};

} // namespace deskflow

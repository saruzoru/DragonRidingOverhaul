// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

namespace df::voice {
bool Say(RE::Actor* a_speaker, RE::DIALOGUE_DATA::Subtype a_subtype, bool a_inPlayersHead);

bool PlayerSay(RE::DIALOGUE_DATA::Subtype a_subtype);

bool RemoveFromFaction(RE::Actor* a_actor, RE::TESFaction* a_faction);

}

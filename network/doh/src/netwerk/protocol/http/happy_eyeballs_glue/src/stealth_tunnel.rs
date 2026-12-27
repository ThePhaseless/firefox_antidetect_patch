/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh)

//! The delay between two connection attempts behind the proxy of the session: the delay of the pref plus the cost of the tunnel
//! of that proxy (StealthTunnelCost.h, which gives 0 everywhere else).

extern "C" {
    fn stealth_tunnel_cost_ms() -> u32;
}

pub(crate) fn stealth_add(delay_ms: u32) -> u32 {
    // SAFETY: a function with no argument that reads a thread local.
    delay_ms.saturating_add(unsafe { stealth_tunnel_cost_ms() })
}

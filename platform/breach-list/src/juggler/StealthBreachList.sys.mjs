/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/**
 * One list of breaches for the whole browser, not one for each window that ever closed.
 *
 * A defect of Mozilla's, still on its main branch on 24/12/2026. The trust panel of every browser window makes a BreachAlertsData of its own (browser/base/content/browser-trustPanel.js), and
 * its first getAllBreaches() puts a "sync" listener on the Remote Settings client of the collection, which is one for the browser, and never takes it away. The listener keeps the instance and
 * the instance keeps its own copy of the list, 0.4 MB: a window that closes leaves it in the parent process for good. Here every page and every context is a window, so a browser that opened and
 * closed a thousand pages held 400 MB.
 *
 * The last line of BreachAlertsData.sys.mjs hands its class here, before anything has made an instance: what an instance is asked is answered by one instance, made at the first question. The
 * windows read the same array, which none of them changes, and the list is read once.
 * (juggler/tests/a_closed_window_leaves_no_breach_list_behind.test.mjs)
 */
export function stealthShareBreachList(BreachAlertsData) {
  let one = null;
  for (const name of ['getAllBreaches', 'subscribe']) {
    const method = BreachAlertsData.prototype[name];
    BreachAlertsData.prototype[name] = function(...args) {
      one ??= new BreachAlertsData();
      return method.apply(one, args);
    };
  }
}

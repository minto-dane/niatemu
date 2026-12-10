#ifndef NIATEMU_RESOURCE_POLICY_H
#define NIATEMU_RESOURCE_POLICY_H

/* Central resource-access policy for terminal escape-driven features.
 *
 * Threat model: terminal output is fully attacker-controlled (a remote
 * host reached over ssh can emit arbitrary byte sequences). Any feature
 * that touches local resources is classified here and enforced at a
 * single decision point rather than ad hoc per feature.
 *
 * Classification matrix:
 *
 *   capability                direction    policy
 *   ------------------------- ------------ ------------------------------
 *   clipboard write (OSC52)   local write  config-gated, size-capped
 *   clipboard read            local READ   never implemented (exfiltration)
 *   desktop notification      side channel rate-limited, length-capped
 *   hyperlink open (OSC8)     process exec user confirmation + strict scheme
 *   image file medium         local READ   always denied
 *   image shm medium          local READ   never implemented
 *   info queries (DA/XTVER)   disclose     allowed: normal terminal operation
 *   color/palette queries     disclose     allowed: no sensitive content
 *   working directory (OSC7)  disclose     local only, no action taken
 *
 * Invariants enforced in code:
 *  - no escape sequence may cause a local file to be opened for reading
 *  - no escape sequence may cause clipboard contents to leave the process
 *  - externally visible side effects (notifications, window raises) are
 *    rate-limited so a hostile stream cannot flood the user
 */

/* notification flood protection: at most this many desktop notifications
   per window of seconds; excess are dropped silently */
#define RESOURCE_POLICY_NOTIFICATION_MAX 4u
#define RESOURCE_POLICY_NOTIFICATION_WINDOW_MS 10000u

#endif

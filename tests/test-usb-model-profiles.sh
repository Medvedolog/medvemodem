#!/bin/sh
# Exercise the exact production matcher, not only the profile JSON shape.
set -eu
cd "$(dirname "$0")/.."
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
cat > "$tmp/match.c" <<'C'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "profile.h"

static const char *profile_dir;

static void check(const char *vid, const char *pid, const char *driver, const char *model,
                  const char *expected, const char *owner, int exact)
{
    struct mm_profile_match match;
    json_object *ifaces = json_object_new_array();
    json_object *entry = json_object_new_object();
    json_object *policy, *owners, *flag;
    const char *flags[] = { "allow_direct_at_when_mm_owned", "allow_dynamic_new_id", "allow_usb_rebind" };

    json_object_object_add(entry, "driver", json_object_new_string(driver));
    json_object_array_add(ifaces, entry);
    int rc = mm_profile_resolve_usb_enriched(profile_dir, vid, pid, NULL, NULL,
                                            NULL, model, NULL, ifaces, &match);
    if (rc < 0 || !match.operational || match.ambiguous || strcmp(match.id, expected) ||
        (exact && strcmp(mm_profile_fit(&match), "exact"))) {
        fprintf(stderr, "%s:%s %s [%s]: expected %s, got %s (%d %s)\n",
                vid, pid, driver, model ? model : "no model", expected, match.id, rc,
                rc >= 0 ? mm_profile_fit(&match) : "no match");
        exit(1);
    }
    policy = json_object_object_get(match.profile, "policy");
    owners = json_object_object_get(policy, "owner_priority");
    if (owner && (!owners ||
        strcmp(json_object_get_string(json_object_array_get_idx(owners, 0)), owner)))
        abort();
    if (exact) {
        for (size_t i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
            flag = json_object_object_get(policy, flags[i]);
            if (!flag || json_object_get_boolean(flag)) abort();
        }
    }
    mm_profile_match_clear(&match);
    json_object_put(ifaces);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    profile_dir = argv[1];
    check("2c7c", "0512", "qmi_wwan", "Quectel EM12-G", "quectel-em12-g", "qmodem", 1);
    check("2c7c", "0512", "cdc_mbim", "EM160RGL", "quectel-em160r-gl", "qmodem", 1);
    check("2c7c", "0512", "qmi_wwan", "EG18-EA", "quectel", "qmodem", 0);
    check("2c7c", "0512", "qmi_wwan", NULL, "quectel", "qmodem", 0);
    check("2c7c", "0512", "option", "EM12-G", "quectel", "qmodem", 0);
    check("2c7c", "0801", "qmi_wwan", "RM520N-GL", "quectel-rm520n-gl-usb", "qmodem", 1);
    check("2c7c", "0801", "cdc_mbim", "RM520NGL", "quectel-rm520n-gl-usb", "qmodem", 1);
    check("2c7c", "0801", "cdc_mbim", "RG520N-EU", "quectel", "qmodem", 0);
    check("2c7c", "0801", "cdc_mbim", "RM521F-GL", "quectel", "qmodem", 0);
    check("19d2", "1432", "qmi_wwan", "MF286A", "zte-mf286-usb-1432", "modemmanager", 1);
    check("19d2", "1485", "qmi_wwan", "ZTE MF286D", "zte-mf286d-usb-1485", "modemmanager", 1);
    check("19d2", "1485", "qmi_wwan", "MF289F", "zte-mf286d-usb-1485", "modemmanager", 1);
    check("19d2", "1489", "option", "MF286RA", "zte-mf286r-usb-1489", "modemmanager", 1);
    check("19d2", "1489", "option", "MF286D", "zte", "modemmanager", 0);
    check("19d2", "1485", "qmi_wwan", NULL, "zte", "modemmanager", 0);
    check("19d2", "1485", "qmi_wwan", "MF79U", "zte", "modemmanager", 0);
    puts("PASS: named modem USB matches, shared-ID fallbacks and unchanged owner policies");
    return 0;
}
C
# json-c is the only dependency of src/profile.c.
# shellcheck disable=SC2046
"${CC:-cc}" -std=c99 -I src $(pkg-config --cflags json-c) "$tmp/match.c" src/profile.c $(pkg-config --libs json-c) -o "$tmp/match"
"$tmp/match" "$PWD/profiles/generic"

#!/usr/bin/env python3
"""Run the opt-in KMS hint policy against the patched wlroots helper, not a display."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

source = Path(sys.argv[1]).read_text()
start = source.index("static uint32_t primary_damage_hint(")
end = source.index("\nstatic bool add_connector(", start)
helper = source[start:end]

with tempfile.TemporaryDirectory(prefix="kms-damage-hint-") as work:
    work = Path(work)
    (work / "hint.inc").write_text(helper)
    (work / "test.c").write_text(r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define WLR_OUTPUT_STATE_LAYERS 0x10u
struct wlr_output_layer_state { const void *buffer; };
struct wlr_output_state {
    unsigned committed;
    size_t layers_len;
    const struct wlr_output_layer_state *layers;
};
#include "hint.inc"

int main(void) {
    const struct wlr_output_layer_state inactive[] = {{0}, {0}}, active[] = {{0}, {(void *)1}};
    struct wlr_output_state state = {WLR_OUTPUT_STATE_LAYERS, 2, active};
    unsetenv("ANDROMEDA_KMS_FULL_PRIMARY_DAMAGE");
    assert(primary_damage_hint(&state, 123) == 123);
    setenv("ANDROMEDA_KMS_FULL_PRIMARY_DAMAGE", "0", 1);
    assert(primary_damage_hint(&state, 123) == 123);
    setenv("ANDROMEDA_KMS_FULL_PRIMARY_DAMAGE", "10", 1);
    assert(primary_damage_hint(&state, 123) == 123);
    setenv("ANDROMEDA_KMS_FULL_PRIMARY_DAMAGE", "1", 1);
    assert(primary_damage_hint(&state, 123) == 0);
    assert(primary_damage_hint(&state, 0) == 0);
    state.layers = inactive;
    assert(primary_damage_hint(&state, 123) == 123);
    state.layers = active;
    state.committed = 0;
    assert(primary_damage_hint(&state, 123) == 123);
    state.committed = WLR_OUTPUT_STATE_LAYERS;
    state.layers_len = 0;
    assert(primary_damage_hint(&state, 123) == 123);
    puts("8 cases pass: only opted-in layered frames change a nonzero hint");
}
''')
    subprocess.run(
        [*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-O2", "-Wall", "-Wextra",
         "-Werror", str(work / "test.c"), "-o", str(work / "test")],
        check=True,
    )
    subprocess.run([str(work / "test")], check=True)

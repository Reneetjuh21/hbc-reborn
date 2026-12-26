"""The changed apps the menu still has to reload: no limit, each folder once, oldest first."""
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
MAIN = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "changeq.h"
static changeq q;
static bool add(const char *name) {
	changeq_node *n = malloc(sizeof(*n));
	bool kept;
	snprintf(n->name, sizeof(n->name), "%s", name);
	kept = changeq_add(&q, n);
	if (!kept)
		free(n);
	return kept;
}
static void take(const char *want) {
	changeq_node *n = changeq_take(&q);
	assert(n && !strcmp(n->name, want));
	free(n);
}
int main(void) {
	char name[64];
	int i, round;
	assert(!changeq_take(&q));
	for (round = 0; round < 2; ++round) {   /* again, once it has been emptied */
		for (i = 0; i < 1000; ++i) {
			snprintf(name, sizeof(name), "app%d", i);
			assert(add(name));
			assert(!add(name));
		}
		assert(!add("APP0") && !add("App999"));
		for (i = 0; i < 1000; ++i) {
			snprintf(name, sizeof(name), "app%d", i);
			take(name);
		}
		assert(!changeq_take(&q));
	}
	/* Added between takes; one taken may come again. */
	add("a"); add("b"); take("a"); assert(add("a")); take("b"); take("a");
	assert(!q.first && !q.last);
	return 0;
}
"""


@unittest.skipUnless(CC, "no host C compiler")
class ChangeQueueTest(unittest.TestCase):
    def test_queue(self):
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = pathlib.Path(tmp, "main.c"), pathlib.Path(tmp, "changeq")
            src.write_text(MAIN)
            base = [CC, "-D_DEFAULT_SOURCE", "-std=c99", "-g", "-Wall", "-Wextra", "-Werror",
                    f"-I{ROOT / 'channel/channelapp/source'}", str(src), "-o", str(exe)]
            if subprocess.run(base + ["-fsanitize=address,undefined"], capture_output=True).returncode:
                subprocess.run(base, check=True)
            subprocess.run([str(exe)], check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()

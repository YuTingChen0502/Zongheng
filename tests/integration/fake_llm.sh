#!/bin/sh
# Stand-in for tools/llm_call.sh in the integration test (no API key in CI): reads the prompt the
# LLM player wrote and answers in the same line format, with a legal move, a call and a message.
awk '
/^你是 / { me = substr($2, 1, 1) }
/^地圖/ { inmap = 1; next }
inmap && /\|/ {
    rows++
    n = split($0, cell, " \\| ")
    for (i = 1; i <= n; i++) {
        split(cell[i], f, " ")
        for (j = 3; j <= length(f); j++)
            if (!from && substr(f[j], 1, 1) == me && substr(f[j], 2) + 0 > 0) { from = f[1]; width = n }
    }
    next
}
inmap { inmap = 0 }
END {
    print "note fake answer for the integration test"
    if (from) {
        col = substr(from, 1, 1); row = substr(from, 2) + 0
        to = (row < rows) ? col (row + 1) : col (row - 1)
        print "move " from " " to " 0"
    }
    other = (me == "A") ? "B" : "A"
    print "allow " other
    print "call " other
    print "say 要不要聯手？"
}'

#!/bin/sh
# The short highlights of the last versions, for the router's update card and the bot (the owner, 2026-11-14: «с
# демонстрацией хайлайтов обновления кратких с гитхаба»): from docs/CHANGELOG.md, the newest 12 sections, each as
#   ## <version>
#   - <the bold lead of a bullet, or its first words>
# Published as the release's HIGHLIGHTS.txt beside the archives (and in its SHA256SUMS).
#   highlights.sh [CHANGELOG]
set -eu
# the cut counts characters, not bytes, so a Russian line never ends in half a letter (bench r22: «д\ufffd…»)
LC_ALL=C awk '
	function chars(s,   i, n, c) { n = 0; for (i = 1; i <= length(s); i++) { c = substr(s, i, 1); if (c < "\200" || c >= "\300") n++ } return n }
	function head(s, max,   i, n, c) {
		n = 0
		for (i = 1; i <= length(s); i++) { c = substr(s, i, 1); if ((c < "\200" || c >= "\300") && ++n > max) return substr(s, 1, i - 1) }
		return s
	}
	/^## [0-9]/ { if (++n > 12) exit; split($0, w, " "); print "## " w[2]; next }
	n && /^- / {
		t = substr($0, 3)
		if (match(t, /^\*\*[^*]+\*\*/)) t = substr(t, 3, RLENGTH - 4)
		else if (substr(t, 1, 2) == "**") { t = substr(t, 3); sub(/[ ,;:]+$/, "", t); t = t "…" }	# a lead wrapped onto the next line
		else { sub(/[:.].*$/, "", t); if (chars(t) > 110) t = head(t, 107) "…" }
		gsub(/`|\*\*/, "", t)
		print "- " t
	}
' "${1:-docs/CHANGELOG.md}"

{ date; for i in 10.0.0.31 10.0.0.32; do R=OK; ping -c2 -W2 "$i" &>/dev/null || R=FAIL; echo "$i: $R"; done; } | tail -2

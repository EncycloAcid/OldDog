cd /data/local/tmp && echo one > f && echo two >> f && sort -r < f && rm f && ls f 2>/dev/null || echo gone

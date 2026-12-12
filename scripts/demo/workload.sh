# Sourced by record.sh inside the demo container: a few named sample
# processes so the process list has something to show.
spawn() { # name, perl code
    perl -e '$0 = shift; eval shift' "$1" "$2" >/dev/null 2>&1 &
}
spawn web-server 'sleep 3600'
spawn web-worker 'my $x = "w" x (40 << 20); sleep 3600'
spawn web-worker 'my $x = "w" x (36 << 20); sleep 3600'
spawn db-main    'my $x = "d" x (90 << 20); while (1) { for (1..300000) {} select undef, undef, undef, 0.05 }'
spawn encoder    'while (1) {}'
spawn encoder    'while (1) { for (1..800000) {} select undef, undef, undef, 0.02 }'
spawn backup     'while (1) { for (1..200000) {} select undef, undef, undef, 0.2 }'
spawn cron       'sleep 3600'
unset -f spawn

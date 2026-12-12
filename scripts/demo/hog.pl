# A test program that grows its memory until the demo rule stops it.
$0 = "hog";
my @chunks;
for (1 .. 40) {
    push @chunks, "h" x (10 << 20);
    select undef, undef, undef, 0.25;
}
sleep 60;

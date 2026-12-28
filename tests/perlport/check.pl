# What the perl package does on the target (tests/boot/ports_test.py, step l): one line for each part that works, and it
# dies at the first that does not.
#
#     perl check.pl
use strict;
use warnings;
use utf8;

use Digest::SHA qw(sha256_hex);
use Encode qw(decode encode);
use File::Find;
use File::Temp qw(tempdir);
use IO::Select;
use IO::Socket::INET;
use IPC::Open3;
use List::Util qw(sum shuffle);
use POSIX qw(:sys_wait_h setlocale LC_ALL strftime);
use Storable qw(dclone);
use Time::HiRes qw(time sleep);
use Unicode::Normalize;

$SIG{ALRM} = sub { die "a part took more than a minute\n" };

sub part {
    my ($name, $what) = @_;
    alarm 60;
    $what->();
    alarm 0;
    print "$name ok\n";
}

sub is {
    my ($got, $want, $what) = @_;
    die "$what: got '" . ($got // 'undef') . "', not '$want'\n" unless defined $got && $got eq $want;
}

$| = 1;
print "perl: ", sprintf("%vd", $^V), "\n";

part text => sub {
    my %count;
    $count{lc $1}++ while "The cat, the hat and THE rest" =~ /\b(t\w+)/gi;
    is(join(",", map {"$_=$count{$_}"} sort keys %count), "the=3", "words counted");
    is(NFD("\x{e9}"), "e\x{301}", "a letter taken apart");
    is(length(encode("UTF-8", "h\x{e9}llo \x{4e16}")), 10, "UTF-8 bytes");
    is(join("", "caf\x{e9}" =~ /\p{Lu}|\p{Ll}/g), "caf\x{e9}", "Unicode's classes");
    is(sprintf("%.3f %s", 1 / 3, 2**53), "0.333 9.00719925474099e+15", "numbers");
    is(setlocale(LC_ALL, "C"), "C", "the locale");
    is(strftime("%Y-%m-%d", gmtime(86400 * 365)), "1971-01-01", "a date");
    my $deep = dclone({ a => [1, { b => 2 }] });
    is($deep->{a}[1]{b}, 2, "a copy in depth");
    is(sum(shuffle(1 .. 100)), 5050, "a sum");
    is(substr(sha256_hex("abc"), 0, 16), "ba7816bf8f01cfea", "SHA-256");
};

part files => sub {
    my $dir = tempdir(CLEANUP => 1);
    for my $n (1 .. 50) {
        open my $f, ">:utf8", "$dir/f$n" or die "f$n: $!\n";
        print $f "line $_ of $n\n" for 1 .. 20;
        close $f or die "f$n: $!\n";
    }
    my $lines = 0;
    find(sub { return unless -f; open my $f, "<", $_ or die "$_: $!\n"; $lines++ while <$f> }, $dir);
    is($lines, 1000, "lines read again");
    my @sorted = sort { -s "$dir/$a" <=> -s "$dir/$b" || $a cmp $b } map { s{.*/}{}r } glob "$dir/f*";
    is(scalar(@sorted), 50, "names");
    {
        local ($^I, @ARGV) = (".old", "$dir/f7");
        while (<>) { s/line/LINE/; print }
    }
    open my $f, "<", "$dir/f7" or die "f7: $!\n";
    is(scalar(<$f>), "LINE 1 of 7\n", "a file edited in place");
    ok_lock($f);
    is((stat "$dir/f7.old")[7], (stat "$dir/f7")[7], "sizes");
};

sub ok_lock {
    use Fcntl ":flock";
    flock($_[0], LOCK_EX | LOCK_NB) or die "flock: $!\n";
}

part processes => sub {
    my @kids;
    for my $n (1 .. 8) {
        my $pid = fork() // die "fork: $!\n";
        POSIX::_exit($n) if $pid == 0;
        push @kids, $pid;
    }
    is(sum(map { waitpid($_, 0); WEXITSTATUS($?) } @kids), 36, "their statuses");
    my $pid = open3(my $in, my $out, undef, "tr", "a-z", "A-Z");
    print $in "through a pipe\n";
    close $in;
    is(scalar(<$out>), "THROUGH A PIPE\n", "open3");
    waitpid $pid, 0;
    is(qx(printf '%s' shell; exit 3) . ($? >> 8), "shell3", "a command's output and status");
    my $hit = 0;
    local $SIG{USR1} = sub { $hit++ };
    kill USR1 => $$;
    is($hit, 1, "a signal");
};

part network => sub {
    my $server = IO::Socket::INET->new(Listen => 20, LocalAddr => "127.0.0.1", Proto => "tcp") or die "listen: $!\n";
    my $port = $server->sockport;
    my $pid = fork() // die "fork: $!\n";
    if ($pid == 0) {
        my $select = IO::Select->new($server);
        my $left = 20;
        while ($left) {
            for my $s ($select->can_read(30)) {
                if ($s == $server) { $select->add($server->accept); next }
                my $line = <$s>;
                print $s scalar reverse(chomp($line) ? $line : ""), "\n";
                $select->remove($s);
                close $s;
                $left--;
            }
        }
        POSIX::_exit(0);
    }
    my @clients = map { IO::Socket::INET->new(PeerAddr => "127.0.0.1", PeerPort => $port) or die "connect: $!\n" } 1 .. 20;
    print { $clients[$_] } "client$_\n" for reverse 0 .. 19;
    is(join("", map { scalar readline $clients[$_] } 0 .. 19), join("", map { reverse("client$_") . "\n" } 0 .. 19), "echoes");
    waitpid $pid, 0;
    is($?, 0, "the server");
};

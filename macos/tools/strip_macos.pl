# Print a C/C++ file as a non-macOS compiler would see its platform branches: macOS macros count as undefined.
use strict; my $mac=qr/(?:XRT_OS_OSX|__APPLE__|XRT_GRAPHICS_BUFFER_HANDLE_IS_METAL_TEXTURE)/;
sub simp{ my $e=shift; $e=~s{/\*.*?\*/|//.*$}{}g; $e=~s/defined\s*\(\s*$mac\s*\)|defined\s+$mac\b/0/g;
 $e=~s/defined\s+(\w+)/defined($1)/g; my $p='';
 while($e ne $p){$p=$e; $e=~s/!\s*0\b/1/g; $e=~s/!\s*1\b/0/g; $e=~s/\(\s*([01])\s*\)/$1/g unless $e=~/defined\(\s*[01]\s*\)/;
  $e=~s/(?:!\s*)?\w+\([^()]*\)\s*&&\s*0\b/0/g; $e=~s/\b0\s*&&\s*(?:!\s*)?\w+\([^()]*\)/0/g; $e=~s/\s*&&\s*1\b//g; $e=~s/\b1\s*&&\s*//g;
  $e=~s/\s*\|\|\s*0\b//g; $e=~s/\b0\s*\|\|\s*//g; }
 $e=~s/^\s+|\s+$//g; $e }
my @s; # frames: emit(parent), live, opened, done
sub live{ for(@s){return 0 unless $_->{live}} 1 }
sub par{ for(@s[0..$#s-1]){return 0 unless $_->{live}} 1 }
while(my $l=<STDIN>){
 if($l=~/^\s*#\s*(if|ifdef|ifndef)\b(.*)/){ my($k,$c)=($1,$2); my $r; $c=~s/^\s+|\s+$//g;
  if($k eq 'ifdef'){$c=~s{\s*(//|/\*).*}{}; $r=simp("defined($c)")} elsif($k eq 'ifndef'){$c=~s{\s*(//|/\*).*}{}; $r=simp("!defined($c)")} else{$r=simp($c)}
  my $touched=$l=~$mac; push @s,{live=>1,opened=>0,done=>0};
  if($touched&&$r eq '0'){$s[-1]{live}=0} elsif($touched&&$r eq '1'){$s[-1]{done}=1} else{$s[-1]{opened}=1; print "#if $r\n" if par()} next }
 if($l=~/^\s*#\s*elif\b(.*)/){ my $f=$s[-1]; my $r=simp($1); if($f->{done}){$f->{live}=0;next} if($r eq '0'){$f->{live}=0;next}
  $f->{live}=1; if(!$f->{opened}){ if($r eq '1'){$f->{done}=1}else{$f->{opened}=1; print "#if $r\n" if par()} } else{ print "#elif $r\n" if par() } next }
 if($l=~/^\s*#\s*else\b/){ my $f=$s[-1]; if($f->{done}){$f->{live}=0;next} $f->{live}=1; if($f->{opened}){print "#else\n" if par()}else{$f->{done}=1} next }
 if($l=~/^\s*#\s*endif\b/){ my $f=$s[-1]; print "#endif\n" if $f->{opened}&&par(); pop @s; next }
 print $l if live() && $l!~/^\s*$/;
}

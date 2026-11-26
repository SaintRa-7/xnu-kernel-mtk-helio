# Puts the XNU payload into the last 96 MiB of the A40's cache partition, from TWRP, where sboot reads it
# (SBOOT_PAYLOAD_PART=cache, SBOOT_PAYLOAD_TAIL=96 MiB). Checked before and after; boot and everything else
# are left alone.
#
#   .\payload-flash.ps1 -Check              only looks: the partition, its ext4 file system, where the tail starts
#   .\payload-flash.ps1 -Shrink             makes cache's file system end before the tail (e2fsck, then resize2fs
#                                           to 300 MiB; CherishOS uses 68 KB of it). Once; it says if not needed
#   .\payload-flash.ps1 -Tail a40-payload-tail.bin    writes the payload, reads it back, checks the file system
#
# The phone must be in TWRP (adb shows "recovery"). /cache is unmounted first.
param([switch]$Check, [switch]$Shrink, [string]$Tail)
$ErrorActionPreference = 'Stop'
$env:Path = [Environment]::GetEnvironmentVariable('Path','Machine') + ';' + [Environment]::GetEnvironmentVariable('Path','User')
Set-Location (Split-Path -Parent $MyInvocation.MyCommand.Path)
$DEV = '/dev/block/by-name/cache'
$TAILSIZE = 96 * 1024 * 1024

function Sh([string]$cmd) { return (adb shell $cmd | Out-String).Trim() }

if (-not (adb devices | Select-String 'recovery')) { throw "the phone is not in TWRP: adb reboot recovery first" }
if ((Sh 'getprop ro.product.device') -notmatch 'a40') { throw "this is not the A40" }
Sh "umount /cache 2>/dev/null; true" | Out-Null
$size = [int64](Sh "blockdev --getsize64 $DEV")
$tailStart = $size - $TAILSIZE
$info = Sh "tune2fs -l $DEV"
if ($info -notmatch 'Block count:\s+(\d+)') { throw "no ext4 file system on cache? tune2fs says:`n$info" }
$blocks = [int64]$Matches[1]
if ($info -notmatch 'Block size:\s+(\d+)') { throw "tune2fs gave no block size" }
$bsize = [int64]$Matches[1]
$fsEnd = $blocks * $bsize
"cache: $size bytes; its ext4 file system ends at $fsEnd; the payload's tail starts at $tailStart"
$fits = $fsEnd -le $tailStart
if ($fits) { "  the file system ends before the tail: ok" } else { "  the file system reaches into the tail: -Shrink first" }

if ($Check) { return }

if ($Shrink) {
	if ($fits) { "nothing to shrink"; return }
	"e2fsck -f -y (a check first, as resize2fs wants):"
	adb shell "e2fsck -f -y $DEV"
	"resize2fs to 300M:"
	adb shell "resize2fs $DEV 300M"
	$info = Sh "tune2fs -l $DEV"
	$null = $info -match 'Block count:\s+(\d+)'
	$fsEnd = [int64]$Matches[1] * $bsize
	if ($fsEnd -gt $tailStart) { throw "still $fsEnd bytes: not shrunk" }
	adb shell "e2fsck -f -n $DEV"
	"cache's file system now ends at $fsEnd, before the tail at ${tailStart}: done"
	return
}

if ($Tail) {
	if (-not $fits) { throw "cache's file system reaches into the tail: run -Shrink first; nothing written" }
	$file = Get-Item $Tail
	if ($file.Length -gt $TAILSIZE) { throw "$($file.Length) bytes: more than the tail" }
	$want = (Get-FileHash $file.FullName -Algorithm SHA256).Hash.ToLower()
	"payload tail: $($file.FullName)  $($file.Length) bytes  sha256 $want"
	adb push $file.FullName /tmp/tail.bin | Out-Null
	$onphone = (Sh 'sha256sum /tmp/tail.bin').Split(' ')[0]
	if ($onphone -ne $want) { throw "the copy on the phone differs ($onphone): nothing was written" }
	$seek = $tailStart / 512
	"writing at block $seek of cache"
	adb shell "dd if=/tmp/tail.bin of=$DEV bs=512 seek=$seek && sync"
	$n = $file.Length
	$count = [math]::Ceiling($n / 512)
	$back = (Sh "dd if=$DEV bs=512 skip=$seek count=$count 2>/dev/null | head -c $n | sha256sum").Split(' ')[0]
	adb shell 'rm /tmp/tail.bin'
	if ($back -ne $want) { throw "READ BACK DIFFERS ($back)" }
	"read back: the same. The file system:"
	adb shell "e2fsck -f -n $DEV"
	"done: the payload is in cache's last 96 MiB"
	return
}
"say -Check, -Shrink or -Tail FILE"

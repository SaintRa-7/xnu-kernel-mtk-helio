# Writes an image to the A40's boot partition from TWRP, checked before and after. Nothing else is touched.
#   .\flash.ps1 -Image build\boot-fbtest.img        the test
#   .\flash.ps1 -Image ..\phone\twrp\boot.img       back to CherishOS's own boot image
# The phone must be in TWRP (adb shows "recovery"). It is not rebooted: that is your step.
param([Parameter(Mandatory = $true)][string]$Image)
$ErrorActionPreference = 'Stop'
$env:Path = [Environment]::GetEnvironmentVariable('Path','Machine') + ';' + [Environment]::GetEnvironmentVariable('Path','User')
Set-Location (Split-Path -Parent $MyInvocation.MyCommand.Path)

$file = Get-Item $Image
$want = (Get-FileHash $file.FullName -Algorithm SHA256).Hash.ToLower()
"image: $($file.FullName)  $($file.Length) bytes  sha256 $want"

$state = (adb get-state 2>&1 | Out-String).Trim()
$device = (adb devices | Select-String 'recovery')
if (-not $device) { throw "the phone is not in TWRP (adb get-state: $state). Boot it into recovery first." }
$codename = (adb shell getprop ro.product.device).Trim()
if ($codename -ne 'a40') { throw "this is not the A40 (ro.product.device = $codename)" }
$size = [int64]((adb shell 'blockdev --getsize64 /dev/block/by-name/boot').Trim())
if ($file.Length -ne $size) { throw "the image is $($file.Length) bytes, the boot partition ${size}: refusing" }

adb push $file.FullName /tmp/flash.img | Out-Null
$onphone = (adb shell 'sha256sum /tmp/flash.img').Split(' ')[0].Trim()
if ($onphone -ne $want) { throw "the copy on the phone differs ($onphone): nothing was written" }
"on the phone: same sha256; writing the boot partition"
adb shell 'dd if=/tmp/flash.img of=/dev/block/by-name/boot bs=1048576 && sync'
$readback = (adb shell 'sha256sum /dev/block/by-name/boot').Split(' ')[0].Trim()
adb shell 'rm /tmp/flash.img'
if ($readback -ne $want) { throw "READ BACK DIFFERS ($readback): write the original back with .\flash.ps1 -Image ..\phone\twrp\boot.img" }
"boot partition read back: same sha256. Done. Reboot with:  adb reboot"

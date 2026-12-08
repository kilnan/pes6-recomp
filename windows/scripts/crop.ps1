param([string]$in,[string]$out,[int]$x,[int]$y,[int]$w,[int]$h)
Add-Type -AssemblyName System.Drawing
$b=[System.Drawing.Bitmap]::FromFile($in)
$c=$b.Clone((New-Object System.Drawing.Rectangle $x,$y,$w,$h),$b.PixelFormat)
$c.Save($out,[System.Drawing.Imaging.ImageFormat]::Png)

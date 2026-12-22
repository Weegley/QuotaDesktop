Add-Type -AssemblyName System.Drawing
$images = foreach ($n in 16,24,32,48,64,128,256) {
    $bitmap=[Drawing.Bitmap]::new($n,$n)
    $g=[Drawing.Graphics]::FromImage($bitmap)
    $g.SmoothingMode='AntiAlias'
    $g.ScaleTransform($n/64,$n/64)
    $navy=[Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml('#12344A'))
    $mint=[Drawing.Pen]::new([Drawing.ColorTranslator]::FromHtml('#4EE4BF'),7)
    $white=[Drawing.Pen]::new([Drawing.Color]::White,7)
    $g.FillEllipse($navy,0,0,64,64)
    $g.DrawArc($white,14,13,34,34,55,255)
    $g.DrawArc($mint,14,13,34,34,-40,84)
    $g.DrawLine($mint,33,34,50,51)
    $ms=[IO.MemoryStream]::new()
    $bitmap.Save($ms,[Drawing.Imaging.ImageFormat]::Png)
    ,$ms.ToArray()
    foreach($d in $ms,$mint,$white,$navy,$g,$bitmap){$d.Dispose()}
}
$out=[IO.BinaryWriter]::new([IO.File]::Create("$PSScriptRoot\..\src\quota.ico"))
$out.Write([int]65536)
$out.Write([uint16]$images.Length)
$offset=6+16*$images.Length
foreach($im in $images){
    $out.Write([byte]$im[19]);$out.Write([byte]$im[19]);$out.Write([uint16]0)
    $out.Write([uint16]1);$out.Write([uint16]32);$out.Write([int]$im.Length);$out.Write([int]$offset)
    $offset+=$im.Length
}
foreach($im in $images){$out.Write([byte[]]$im)}
$out.Dispose()

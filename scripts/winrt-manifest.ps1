# Build-time port of the WindowsAppSDK GenerateAppManifestFromAppxFragments inline task (RedirectDlls=false).
# Needed because this VS install has no C# compiler for RoslynCodeTaskFactory.
param([Parameter(Mandatory)][string]$FragmentList,[Parameter(Mandatory)][string]$Out)
$ErrorActionPreference='Stop'
$ns='http://schemas.microsoft.com/appx/manifest/foundation/windows10'
$sb=[System.Text.StringBuilder]::new()
[void]$sb.AppendLine("<?xml version='1.0' encoding='utf-8' standalone='yes'?>`r`n<assembly manifestVersion='1.0'`r`n    xmlns:asmv3='urn:schemas-microsoft-com:asm.v3'`r`n    xmlns:winrtv1='urn:schemas-microsoft-com:winrt.v1'`r`n    xmlns='urn:schemas-microsoft-com:asm.v1'>")
foreach($fragment in Get-Content -LiteralPath $FragmentList | Where-Object {$_}){
 $doc=[xml]::new();$doc.Load($fragment)
 $m=[System.Xml.XmlNamespaceManager]::new($doc.NameTable);$m.AddNamespace('m',$ns)
 foreach($server in $doc.SelectNodes('./m:Fragment/m:Extensions/m:Extension/m:InProcessServer',$m)){
  [void]$sb.AppendLine("    <asmv3:file name='$($server.SelectSingleNode('./m:Path',$m).InnerText)'>")
  foreach($class in $server.SelectNodes('./m:ActivatableClass',$m)){[void]$sb.AppendLine("        <winrtv1:activatableClass name='$($class.GetAttribute('ActivatableClassId'))' threadingModel='both'/>")}
  [void]$sb.AppendLine('    </asmv3:file>')
 }
 foreach($stub in $doc.SelectNodes('./m:Fragment/m:Extensions/m:Extension/m:ProxyStub',$m)){
  $dll=$stub.SelectSingleNode('./m:Path',$m).InnerText
  if($dll -in 'PushNotificationsLongRunningTask.ProxyStub.dll','Microsoft.Windows.Widgets.dll'){continue}
  [void]$sb.AppendLine("    <asmv3:file name='$dll'>")
  $first=$true
  foreach($iface in $stub.SelectNodes('./m:Interface',$m)){
   if($first){[void]$sb.Append("        <asmv3:comClass clsid='{$($stub.GetAttribute('ClassId'))}'/>");$first=$false}
   [void]$sb.AppendLine("        <asmv3:comInterfaceProxyStub name='$($iface.GetAttribute('Name'))' iid='{$($iface.GetAttribute('InterfaceId'))}'/>")
  }
  [void]$sb.AppendLine('    </asmv3:file>')
 }
}
[void]$sb.AppendLine('</assembly>')
[System.IO.File]::WriteAllText($Out,$sb.ToString(),[System.Text.UTF8Encoding]::new($false))

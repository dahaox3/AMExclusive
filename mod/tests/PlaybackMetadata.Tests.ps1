# Generate small ECMA-335 metadata fixtures in the build directory. These are
# declarations only. The test reader uses IMetaDataImport, never managed code.
param([Parameter(Mandatory)][string]$Reader,
      [Parameter(Mandatory)][string]$Directory,
      [Parameter(Mandatory)][string]$Compiler)
$ErrorActionPreference = 'Stop'
[IO.Directory]::CreateDirectory($Directory) | Out-Null
$types = Join-Path $Directory 'TestAttributes.cs'
$attributes = Join-Path $Directory 'TestAttributes.dll'
$metadata = Join-Path $Directory 'AMP.Services.winmd'
$player = Join-Path $Directory 'TestPlayer.cs'
[IO.File]::WriteAllText($types, @"
namespace Windows.Foundation.Metadata {
    public class GuidAttribute : System.Attribute {
        public GuidAttribute(uint a, ushort b, ushort c, byte d, byte e, byte f,
                             byte g, byte h, byte i, byte j, byte k) {}
    }
    public class StaticAttribute : System.Attribute {
        public StaticAttribute(System.Type statics, uint version) {}
    }
}
"@)
& $Compiler /nologo /target:library "/out:$attributes" $types
if ($LASTEXITCODE) { throw 'Could not build the metadata attribute types' }
$source = @"
using Windows.Foundation.Metadata;
namespace AMP.Services {
    [Static(typeof(IStatics), 1)] public class Player {}
    [Guid(0xA0123001, 1, 2, 0, 0, 0, 0, 0, 0, 0, 1)]
    public interface IStatics { int Other(); IPlayer Current { get; } }
    [Guid(0xA0123002, 1, 2, 0, 0, 0, 0, 0, 0, 0, 2)]
    public interface IPlayer {
        IItem NowPlayingItem { get; }
        void Other();
        IState PlayerState { get; }
    }
    [Guid(0xA0123003, 1, 2, 0, 0, 0, 0, 0, 0, 0, 3)]
    public interface IState { bool IsPaused { get; } bool IsPlaying { get; } }
    [Guid(0xA0123004, 1, 2, 0, 0, 0, 0, 0, 0, 0, 4)]
    public interface IItem { ulong PlayQueueItemID { get; } }
}
"@
foreach ($variant in @('valid', 'wrong-id-width', 'wrong-bool', 'missing-property', 'wrong-arity')) {
    $body = switch ($variant) {
        'valid' { $source }
        'wrong-id-width' { $source.Replace('ulong PlayQueueItemID', 'uint PlayQueueItemID') }
        'wrong-bool' { $source.Replace('bool IsPlaying', 'int IsPlaying') }
        'missing-property' { $source.Replace('NowPlayingItem', 'OldProperty') }
        'wrong-arity' { $source.Replace('bool IsPaused { get; }', 'bool get_IsPaused(int other);') }
    }
    [IO.File]::WriteAllText($player, $body)
    & $Compiler /nologo /target:library "/reference:$attributes" "/out:$metadata" $player
    if ($LASTEXITCODE) { throw "Could not build $variant metadata" }
    $mode = if ($variant -eq 'valid') { '--fixture' } else { '--invalid' }
    & $Reader $Directory $mode
    if ($LASTEXITCODE) { throw "Metadata check failed for $variant" }
}

using System.Text.RegularExpressions;
using TACTLib;
using TACTLib.Client;
using TACTLib.Client.HandlerArgs;
using TACTLib.Core.Product.Tank;
using TACTLib.Exceptions;
using TankLib;
using TankLib.STU;
using TankLib.STU.Types;
using UnleashedAssetSync.Crypto;

namespace UnleashedAssetSync.Extractors;

public sealed class TankSession {
    public ClientHandler Client { get; }
    public ProductHandler_Tank TankHandler { get; }
    public Dictionary<ushort, HashSet<ulong>> TrackedFiles { get; } = new();
    public string ClientVersion { get; }
    public uint BuildVersion { get; }
    public string Region { get; }
    public string CryptoMode { get; } // "built-in" | "override"
    public int ExtraKeyringCount { get; }

    private TankSession(
        ClientHandler client,
        ProductHandler_Tank tank,
        string clientVersion,
        uint buildVersion,
        string region,
        string cryptoMode,
        int extraKeyringCount) {
        Client = client;
        TankHandler = tank;
        ClientVersion = clientVersion;
        BuildVersion = buildVersion;
        Region = region;
        CryptoMode = cryptoMode;
        ExtraKeyringCount = extraKeyringCount;

        foreach (var asset in tank.m_assets) {
            ushort type = teResourceGUID.Type(asset.Key);
            if (!TrackedFiles.TryGetValue(type, out var set)) {
                set = [];
                TrackedFiles[type] = set;
            }
            set.Add(asset.Key);
        }
    }

    public static (TankSession? Session, uint DetectedBuild, string ClientVersion, string CryptoStatus, string? Error) TryOpen(
        string owDir,
        string language = "enUS",
        string? cmfOverridePath = null,
        string? extraKeyringPath = null,
        bool forceOverride = false) {
        var region = ExternalCryptoRegistry.DetectManifestRegion(owDir);
        string cryptoMode = "built-in";

        var applied = ExternalCryptoRegistry.ApplyCmfOverride(cmfOverridePath, forceOverride, owDir);
        if (applied != null && (forceOverride || !ExternalCryptoRegistry.HasBuiltInProvider(applied.BuildVersion))) {
            cryptoMode = "override";
        }

        // Probe build version without decrypting manifests first so we always report accurate build info even on UnsupportedBuildVersionException
        string clientVersion = "";
        uint buildVersion = 0;
        try {
            var probeArgs = new ClientCreateArgs {
                TextLanguage = language,
                SpeechLanguage = language,
                Online = false,
                HandlerArgs = new ClientCreateArgs_Tank {
                    ManifestRegion = region,
                    LoadManifest = false,
                },
            };
            var probeClient = new ClientHandler(owDir, probeArgs);
            probeClient.InstallationInfo.Values.TryGetValue("Version", out var ver);
            clientVersion = ver ?? "";
            buildVersion = ParseBuildNumber(clientVersion);
        } catch (Exception ex) {
            return (null, 0, "", "invalid-client", $"Cannot open Overwatch CASC at '{owDir}': {ex.Message}");
        }

        if (applied != null && applied.BuildVersion == buildVersion && (forceOverride || !ExternalCryptoRegistry.HasBuiltInProvider(buildVersion))) {
            cryptoMode = "override";
        }

        try {
            var args = new ClientCreateArgs {
                TextLanguage = language,
                SpeechLanguage = language,
                Online = false,
                HandlerArgs = new ClientCreateArgs_Tank {
                    ManifestRegion = region,
                    LoadManifest = true,
                },
            };

            var client = new ClientHandler(owDir, args);
            int extraKeys = ExternalCryptoRegistry.LoadExtraKeyring(client, extraKeyringPath);

            if (client.ProductHandler is not ProductHandler_Tank tank) {
                return (null, buildVersion, clientVersion, "invalid-client", $"Not an Overwatch installation (product={client.Product})");
            }

            if (buildVersion == 0 && tank.m_rootContentManifest != null) {
                buildVersion = tank.m_rootContentManifest.m_header.m_buildVersion;
            }

            var session = new TankSession(client, tank, clientVersion, buildVersion, region, cryptoMode, extraKeys);
            return (session, buildVersion, clientVersion, cryptoMode, null);
        } catch (Exception ex) when (ex is UnsupportedBuildVersionException || ex.InnerException is UnsupportedBuildVersionException) {
            var msg = ex.InnerException?.Message ?? ex.Message;
            return (null, buildVersion, clientVersion, "unsupported-build", msg);
        } catch (Exception ex) {
            return (null, buildVersion, clientVersion, "error", ex.Message);
        }
    }

    public Stream? OpenFile(ulong guid) {
        if (guid == 0) return null;
        try {
            return TankHandler.OpenFile(guid);
        } catch (BLTEKeyException) {
            return null;
        } catch {
            return null;
        }
    }

    public teStructuredData? OpenSTU(ulong guid) {
        using var stream = OpenFile(guid);
        if (stream == null) return null;
        try {
            return new teStructuredData(stream);
        } catch {
            return null;
        }
    }

    public T? GetInstance<T>(ulong guid) where T : STUInstance {
        using var stu = OpenSTU(guid);
        return stu?.GetMainInstance<T>();
    }

    public string? GetString(ulong guid) {
        if (guid == 0) return null;
        using var stream = OpenFile(guid);
        if (stream == null) return null;
        try {
            var str = new teString(stream);
            return CleanString(str.Value);
        } catch {
            return null;
        }
    }

    public static string? CleanString(string? value) {
        if (string.IsNullOrWhiteSpace(value)) return null;
        var s = value.Replace("\0", "").Replace("\r\n", " ").Replace('\n', ' ').Trim();
        return string.IsNullOrWhiteSpace(s) ? null : s;
    }

    public static uint ParseBuildNumber(string? clientVersion) {
        if (string.IsNullOrWhiteSpace(clientVersion)) return 0;
        var last = clientVersion.Contains('.')
            ? clientVersion.Split('.').LastOrDefault()
            : clientVersion.Split('-').LastOrDefault();
        var digits = Regex.Replace(last ?? "", "[^0-9]", "");
        return uint.TryParse(digits, out var num) ? num : 0;
    }
}

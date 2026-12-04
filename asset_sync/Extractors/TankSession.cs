using System.Reflection;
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

        // Single CASC open with LoadRoot = false: lets us read build version, load extra keyring,
        // and register CMF overrides BEFORE ProductHandler_Tank opens & decrypts root/manifests.
        ClientHandler client;
        string clientVersion = "";
        uint buildVersion = 0;
        try {
            var args = new ClientCreateArgs {
                TextLanguage = language,
                SpeechLanguage = language,
                Online = false,
                LoadRoot = false,
                LoadVFS = false,
                HandlerArgs = new ClientCreateArgs_Tank {
                    ManifestRegion = region,
                    LoadManifest = true,
                },
            };
            client = new ClientHandler(owDir, args);
            client.InstallationInfo.Values.TryGetValue("Version", out var ver);
            clientVersion = ver ?? "";
            buildVersion = ParseBuildNumber(clientVersion);
        } catch (Exception ex) {
            return (null, 0, "", "invalid-client", $"Cannot open Overwatch CASC at '{owDir}': {ex.Message}");
        }

        if (client.Product != TACTProduct.Overwatch) {
            return (null, buildVersion, clientVersion, "invalid-client", $"Not an Overwatch installation (product={client.Product})");
        }

        int extraKeys;
        try {
            extraKeys = ExternalCryptoRegistry.LoadExtraKeyring(client, extraKeyringPath);
        } catch (Exception ex) {
            return (null, buildVersion, clientVersion, "invalid-keyring", ex.Message);
        }

        try {
            ExternalCryptoRegistry.ApplyCmfOverride(cmfOverridePath, forceOverride, owDir, client, language, language, region);
        } catch (Exception ex) {
            return (null, buildVersion, clientVersion, "invalid-override", ex.Message);
        }

        try {
            if (client.CreateProductHandler() is not ProductHandler_Tank tank) {
                return (null, buildVersion, clientVersion, "invalid-client", $"Not an Overwatch installation (product={client.Product})");
            }

            if (buildVersion == 0 && tank.m_rootContentManifest != null) {
                buildVersion = tank.m_rootContentManifest.m_header.m_buildVersion;
            }

            string cryptoMode = ExternalCryptoRegistry.IsExternalOverrideActive(buildVersion) ? "override" : "built-in";
            var session = new TankSession(client, tank, clientVersion, buildVersion, region, cryptoMode, extraKeys);
            return (session, buildVersion, clientVersion, cryptoMode, null);
        } catch (Exception ex) {
            var unsupported = FindInner<UnsupportedBuildVersionException>(ex);
            if (unsupported != null) {
                return (null, buildVersion, clientVersion, "unsupported-build", unsupported.Message);
            }
            var root = UnwrapTargetInvocation(ex);
            return (null, buildVersion, clientVersion, "error", root.Message);
        }
    }

    private static Exception UnwrapTargetInvocation(Exception ex) {
        var cur = ex;
        while (cur is TargetInvocationException tie && tie.InnerException != null) {
            cur = tie.InnerException;
        }
        return cur;
    }

    private static T? FindInner<T>(Exception? ex) where T : Exception {
        for (var cur = ex; cur != null; cur = cur.InnerException) {
            if (cur is T match) return match;
        }
        return null;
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

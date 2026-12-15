using System.Buffers.Binary;
using System.Globalization;
using System.Numerics;
using System.Text;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;
using TankLib;
using TankLib.Chunks;
using TankLib.Math;
using TankLib.STU;
using TankLib.STU.Types;
using TankLib.STU.Types.Enums;

namespace UnleashedAssetSync.Extractors;

public sealed class MapDiffItem {
    [JsonPropertyName("hex_id")] public string HexId { get; set; } = "";
    [JsonPropertyName("map_index")] public uint MapIndex { get; set; }
    [JsonPropertyName("guid")] public string Guid { get; set; } = "";
    [JsonIgnore] public ulong HeaderGuidU64 { get; set; }
    [JsonIgnore] public ulong VariantGuidU64 { get; set; }
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    [JsonPropertyName("mode")] public string Mode { get; set; } = "";
    [JsonPropertyName("tri_filename")] public string TriFilename { get; set; } = "";
    [JsonPropertyName("exists")] public bool Exists { get; set; }
    [JsonPropertyName("is_new")] public bool IsNew { get; set; }
}

public sealed class MapSyncResult {
    [JsonPropertyName("hex_id")] public string HexId { get; set; } = "";
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    [JsonPropertyName("tri_filename")] public string TriFilename { get; set; } = "";
    [JsonPropertyName("vertex_count")] public uint VertexCount { get; set; }
    [JsonPropertyName("triangle_count")] public uint TriangleCount { get; set; }
    [JsonPropertyName("skipped_dynamic_entities")] public uint SkippedDynamicEntities { get; set; }
    [JsonPropertyName("file_bytes")] public long FileBytes { get; set; }
    [JsonPropertyName("written")] public bool Written { get; set; }
    [JsonPropertyName("warning")] public string? Warning { get; set; }
}

public sealed class MapCollisionExtractor {
    private const uint LosCollisionBit = 0x0040u;

    private static readonly string[] CoreModePriority = [
        "hybrid", "escort", "control", "push", "flashpoint", "clash", "assault",
        "practice range", "tutorial", "stadium", "capture the flag", "elimination",
        "skirmish", "deathmatch", "team deathmatch", "bounty hunter",
    ];

    private sealed class ModelCollisionMesh {
        public Vector3[] Vertices = [];
        public uint[] Indices = [];
    }

    private sealed class EntityStaticModels {
        public bool IsDynamic;
        public List<ulong> Models = [];
    }

    private readonly Dictionary<(ulong ModelGuid, bool IncludeConvexHulls), ModelCollisionMesh?> _modelCache = new();
    private readonly Dictionary<ulong, EntityStaticModels> _entityModelsCache = new();

    public static List<MapDiffItem> ScanMaps(TankSession session, string assetsDir) {
        var list = new List<MapDiffItem>();
        if (!session.TrackedFiles.TryGetValue(0x9F, out var mapHeaderGuids)) return list;

        // Index existing *.tri files by 4-hex prefix (case-insensitive)
        var existingByPrefix = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        if (!string.IsNullOrWhiteSpace(assetsDir)) {
            string mapsDir = Path.Combine(assetsDir, "maps");
            if (Directory.Exists(mapsDir)) {
                foreach (var file in Directory.EnumerateFiles(mapsDir, "*.tri")) {
                    var fname = Path.GetFileName(file);
                    int us = fname.IndexOf('_');
                    string prefix = us > 0 ? fname[..us] : Path.GetFileNameWithoutExtension(fname);
                    if (prefix.Length >= 4) {
                        existingByPrefix[prefix.ToUpperInvariant()] = fname;
                    }
                }
            }
        }

        var byHexId = new Dictionary<string, MapDiffItem>(StringComparer.OrdinalIgnoreCase);
        foreach (var headerGuid in mapHeaderGuids.OrderBy(teResourceGUID.Index)) {
            var header = session.GetInstance<STUMapHeader>(headerGuid);
            if (header == null || header.m_78715D57 == null || header.m_78715D57.Length == 0) continue;

            uint mapIndex = teResourceGUID.Index(header.m_map != 0 ? (ulong)header.m_map : headerGuid);
            string hexId = $"{mapIndex & 0xFFFFFF:X4}";

            string? name = session.GetString(header.m_displayName)
                           ?? session.GetString(header.m_0342E00E?.m_D978BBDC ?? 0);
            if (string.IsNullOrWhiteSpace(name)) name = $"map_{hexId}";

            var (bestVariantGuid, bestMode) = PickCanonicalVariant(session, header);
            if (bestVariantGuid == 0) continue;

            bool exists = existingByPrefix.TryGetValue(hexId, out var existingFile);
            string triName = exists && !string.IsNullOrEmpty(existingFile)
                ? existingFile
                : $"{hexId}_{SanitizeMapName(name)}.tri";

            var candidate = new MapDiffItem {
                HexId = hexId,
                MapIndex = mapIndex,
                Guid = teResourceGUID.AsString(headerGuid),
                HeaderGuidU64 = headerGuid,
                VariantGuidU64 = bestVariantGuid,
                Name = name,
                Mode = bestMode,
                TriFilename = triName,
                Exists = exists,
                IsNew = !exists,
            };

            if (!byHexId.TryGetValue(hexId, out var prev) ||
                ModePriorityRank(candidate.Mode) < ModePriorityRank(prev.Mode)) {
                byHexId[hexId] = candidate;
            }
        }

        list.AddRange(byHexId.Values);
        return list.OrderByDescending(m => m.IsNew).ThenBy(m => m.MapIndex).ToList();
    }

    private static int ModePriorityRank(string modeName) {
        string lower = (modeName ?? "").ToLowerInvariant();
        for (int r = 0; r < CoreModePriority.Length; ++r) {
            if (lower.Contains(CoreModePriority[r], StringComparison.Ordinal)) return r;
        }
        return CoreModePriority.Length;
    }

    public MapSyncResult ExtractMap(
        TankSession session,
        MapDiffItem map,
        string assetsDir,
        bool overwrite) {
        var result = new MapSyncResult {
            HexId = map.HexId,
            Name = map.Name,
            TriFilename = map.TriFilename,
        };

        string mapsDir = Path.Combine(assetsDir, "maps");
        string outPath = Path.Combine(mapsDir, map.TriFilename);
        if (!overwrite && File.Exists(outPath)) {
            return result;
        }

        var header = session.GetInstance<STUMapHeader>(map.HeaderGuidU64);
        if (header == null) {
            result.Warning = "Unable to load STUMapHeader";
            return result;
        }

        var outVerts = new List<Vector3>(65536);
        var outIndices = new List<uint>(196608);

        // 1. Placed MODEL_GROUP (0x01)
        var modelGroups = LoadPlaceable(session, header, map.VariantGuidU64, Enums.teMAP_PLACEABLE_TYPE.MODEL_GROUP);
        if (modelGroups?.Placeables != null) {
            foreach (var p in modelGroups.Placeables) {
                if (p is not teMapPlaceableModelGroup mg) continue;
                var mesh = GetOrLoadModelCollision(session, mg.Header.Model, includeConvexHulls: true);
                if (mesh == null) continue;
                for (int g = 0; g < mg.Header.GroupCount && g < mg.Entries.Length; ++g) {
                    var entries = mg.Entries[g];
                    if (entries == null) continue;
                    for (int k = 0; k < entries.Length; ++k) {
                        var e = entries[k];
                        AppendTransformed(outVerts, outIndices, mesh, e.Translation, e.Scale, e.Rotation);
                    }
                }
            }
        }

        // 2. Placed ENTITY (0x0B) -> static-only STUEntityDefinition models (skip doors,
        //    spawn barriers, payloads, Push barricades, moving platforms, breakable railings,
        //    client-side movable physics clutter props, and non-LOS foliage/ragdoll convex hulls
        //    so Embree only bakes permanent LOS architecture and leaves dynamic occlusion to UniCore)
        uint skippedDynamicEntities = 0;
        var entities = LoadPlaceable(session, header, map.VariantGuidU64, Enums.teMAP_PLACEABLE_TYPE.ENTITY);
        if (entities?.Placeables != null) {
            foreach (var p in entities.Placeables) {
                if (p is not teMapPlaceableEntity ent) continue;
                if (HasDynamicInstanceData(ent.InstanceData)) {
                    ++skippedDynamicEntities;
                    continue;
                }
                var entityInfo = GetOrLoadEntityModels(session, ent.Header.EntityDefinition);
                if (entityInfo.IsDynamic) {
                    ++skippedDynamicEntities;
                    continue;
                }
                foreach (var modelGuid in entityInfo.Models) {
                    // Static ENTITY architecture (buildings, walls, dropships, tree trunks) carries
                    // explicit per-triangle LOS masks (STU_537E56E4 & 0x40). ENTITY ConvexHulls
                    // (STU_B3800E70) carry no LOS mask and belong to foliage brush volumes, hanging
                    // physics fixtures, and client-side clutter props, so omit hulls on ENTITY.
                    var mesh = GetOrLoadModelCollision(session, modelGuid, includeConvexHulls: false);
                    if (mesh == null) continue;
                    AppendTransformed(outVerts, outIndices, mesh, ent.Header.Translation, ent.Header.Scale, ent.Header.Rotation);
                }
            }
        }

        // 3. Legacy SINGLE_MODEL (0x02) & MODEL (0x08) if present
        var singleModels = LoadPlaceable(session, header, map.VariantGuidU64, Enums.teMAP_PLACEABLE_TYPE.SINGLE_MODEL);
        if (singleModels?.Placeables != null) {
            foreach (var p in singleModels.Placeables) {
                if (p is not teMapPlaceableSingleModel sm) continue;
                var mesh = GetOrLoadModelCollision(session, sm.Header.Model, includeConvexHulls: true);
                if (mesh == null) continue;
                AppendTransformed(outVerts, outIndices, mesh, sm.Header.Translation, sm.Header.Scale, sm.Header.Rotation);
            }
        }

        if (outVerts.Count == 0 || outIndices.Count < 3) {
            result.Warning = "No LOS collision triangles found for map variant";
            return result;
        }

        WriteOwtrAtomic(outPath, outVerts, outIndices);
        result.VertexCount = (uint)outVerts.Count;
        result.TriangleCount = (uint)(outIndices.Count / 3);
        result.SkippedDynamicEntities = skippedDynamicEntities;
        result.FileBytes = new FileInfo(outPath).Length;
        result.Written = true;
        return result;
    }

    private static (ulong VariantGuid, string ModeName) PickCanonicalVariant(TankSession session, STUMapHeader header) {
        ulong bestGuid = 0;
        string bestMode = "Unknown";
        int bestRank = int.MaxValue;

        int count = header.m_78715D57?.Length ?? 0;
        for (int i = 0; i < count; ++i) {
            var resMap = header.m_78715D57![i];
            ulong variantGuid = resMap.m_BF231F12;
            if (variantGuid == 0) continue;

            // Check that MODEL_GROUP, ENTITY, or SINGLE_MODEL chunk actually exists in CASC
            bool hasPlaceables = false;
            foreach (var ptype in new[] {
                         Enums.teMAP_PLACEABLE_TYPE.MODEL_GROUP,
                         Enums.teMAP_PLACEABLE_TYPE.ENTITY,
                         Enums.teMAP_PLACEABLE_TYPE.SINGLE_MODEL
                     }) {
                ulong pKey = header.GetChunkKey(variantGuid, ptype);
                using var probe = session.OpenFile(pKey);
                if (probe != null) {
                    hasPlaceables = true;
                    break;
                }
            }
            if (!hasPlaceables) continue;

            string modeName = "Standard";
            if (header.m_D97BC44F != null && i < header.m_D97BC44F.Length) {
                var modeInfo = header.m_D97BC44F[i];
                var gm = session.GetInstance<STUGameMode>(modeInfo.m_gameMode);
                modeName = session.GetString(gm?.m_displayName ?? 0) ?? modeName;
            }

            string lower = modeName.ToLowerInvariant();
            int rank = CoreModePriority.Length + i;
            for (int r = 0; r < CoreModePriority.Length; ++r) {
                if (lower.Contains(CoreModePriority[r], StringComparison.Ordinal)) {
                    rank = r;
                    break;
                }
            }

            if (rank < bestRank) {
                bestRank = rank;
                bestGuid = variantGuid;
                bestMode = modeName;
            }
        }

        return (bestGuid, bestMode);
    }

    private static teMapPlaceableData? LoadPlaceable(
        TankSession session,
        STUMapHeader header,
        ulong variantGuid,
        Enums.teMAP_PLACEABLE_TYPE type) {
        ulong key = header.GetChunkKey(variantGuid, type);
        using var stream = session.OpenFile(key);
        if (stream == null) return null;
        try {
            return new teMapPlaceableData(stream, type);
        } catch {
            return null;
        }
    }

    private static bool HasDynamicInstanceData(STUComponentInstanceData[]? instanceData) {
        if (instanceData == null) return false;
        foreach (var inst in instanceData) {
            if (inst is STUStatescriptComponentInstanceData
                or STUParametricMovementComponentInstanceData
                or STUTargetTagInstanceData
                or STU_0993C1FE
                or STU_A53894DC) {
                return true;
            }
        }
        return false;
    }

    private static bool IsDynamicEntityComponent(STUEntityComponent comp) {
        // Scripted/networked/moving/destructible components:
        // - STUStatescriptComponent: spawn doors, yellow one-way spawn barriers, gates, triggers
        // - STUMirroredEntityComponent: server-replicated dynamic state (doors, spawn barriers,
        //   payloads, Push barricades, moving platforms, STUMirroredIdleAnimComponent, etc.)
        // - STUEscortComponent: escort payloads
        // - STURayCastReceiverComponent / STUTargetTagComponent: interactive doors, barriers, targets
        // - STULocalIdleAnimComponent: animated moving platforms / rotating map obstacles
        // - STU_737122F7 / STU_FBBC6291 / STU_66A032BC / STU_FCD6BA0A / STU_92584312:
        //   dynamic movers, checkpoint doors, game-message triggers
        // - STU_B42D3EF2: breakable / destructible railings and props
        // - STUContactSetComponent: client-side movable/knockable/breakable physics clutter props
        //   (spawn books, chairs, monitors, mugs, lamps, hanging signs/chandeliers, Busan panels)
        // - STUVoiceSetComponent / STU_05DE82F2 / STU_F6AAC17F / STU_78199064: NPC/character entities
        if (comp is STUStatescriptComponent
            or STUMirroredEntityComponent
            or STUEscortComponent
            or STURayCastReceiverComponent
            or STULocalIdleAnimComponent
            or STUTargetTagComponent
            or STUContactSetComponent
            or STUVoiceSetComponent
            or STU_05DE82F2
            or STU_F6AAC17F
            or STU_78199064
            or STU_737122F7
            or STU_FBBC6291
            or STU_66A032BC
            or STU_FCD6BA0A
            or STU_92584312
            or STU_B42D3EF2) {
            return true;
        }
        if (comp is STUModelComponent mc) {
            if (mc.m_animBlendTreeSet != 0 ||
                mc.m_36F54327 != 0 ||
                mc.m_FD090EAD != 0 ||
                mc.m_breakableConfig != null ||
                mc.m_rigidBodyConfig != null ||
                mc.m_clothConfig != null) {
                return true;
            }
        }
        return false;
    }

    private EntityStaticModels GetOrLoadEntityModels(TankSession session, ulong entityGuid) {
        if (_entityModelsCache.TryGetValue(entityGuid, out var cached)) return cached;

        var info = new EntityStaticModels();
        var visited = new HashSet<ulong>();
        CollectEntityModels(session, entityGuid, info, visited);
        if (info.IsDynamic) {
            info.Models.Clear();
        }
        _entityModelsCache[entityGuid] = info;
        return info;
    }

    private static void CollectEntityModels(
        TankSession session,
        ulong entityGuid,
        EntityStaticModels output,
        HashSet<ulong> visited) {
        if (entityGuid == 0 || !visited.Add(entityGuid)) return;
        var def = session.GetInstance<STUEntityDefinition>(entityGuid);
        if (def == null) return;

        if (def.m_componentMap != null) {
            foreach (var comp in def.m_componentMap.Values) {
                if (comp == null) continue;
                if (IsDynamicEntityComponent(comp)) {
                    output.IsDynamic = true;
                }
                if (comp is STUModelComponent mc) {
                    ulong modelGuid = mc.m_F5ADE169 != 0 ? (ulong)mc.m_F5ADE169 : (ulong)mc.m_model;
                    if (modelGuid != 0) output.Models.Add(modelGuid);
                }
            }
        }

        if (def.m_childEntityData != null) {
            foreach (var child in def.m_childEntityData) {
                if (child != null && child.m_child != 0) {
                    CollectEntityModels(session, child.m_child, output, visited);
                }
            }
        }
    }

    private ModelCollisionMesh? GetOrLoadModelCollision(TankSession session, ulong modelGuid, bool includeConvexHulls) {
        if (modelGuid == 0) return null;
        var cacheKey = (modelGuid, includeConvexHulls);
        if (_modelCache.TryGetValue(cacheKey, out var cached)) return cached;

        ModelCollisionMesh? parsed = null;
        try {
            using var stream = session.OpenFile(modelGuid);
            if (stream != null) {
                var chunked = new teChunkedData(stream);
                var mstu = chunked.GetChunk<teModelChunk_STU>();
                var stuModel = mstu?.StructuredData;
                if (stuModel?.m_CB4D298D != null &&
                    stuModel.m_breakable == null &&
                    stuModel.m_skeleton == 0) {
                    // Foliage models (Enum_950F7205.xBDC1A69F) use STU_B3800E70 ConvexHulls for
                    // shoot-through bush/canopy brush effects while solid tree trunks use
                    // STU_537E56E4 TriMeshes with LOS bit 0x40; never bake foliage convex hulls.
                    bool allowHulls = includeConvexHulls && stuModel.m_usageCategory != Enum_950F7205.xBDC1A69F;
                    parsed = ExtractCollisionFromStuModel(stuModel, allowHulls);
                }
            }
        } catch {
            parsed = null;
        }

        _modelCache[cacheKey] = parsed;
        return parsed;
    }

    private static ModelCollisionMesh? ExtractCollisionFromStuModel(STUModel model, bool includeConvexHulls) {
        var verts = new List<Vector3>();
        var indices = new List<uint>();

        foreach (var entry in model.m_CB4D298D) {
            var shape = entry?.m_B7C8314A;
            if (shape == null) continue;

            if (shape is STU_537E56E4 triMesh) {
                if (triMesh.m_88FCECD7 == null || triMesh.m_triangles == null) continue;
                int triCount = triMesh.m_triangles.Length / 32;
                int vCount = triMesh.m_88FCECD7.Length;
                if (triCount == 0 || vCount == 0) continue;

                // Filter LOS triangles by (word[7] & 0x0040) != 0 and compact vertices used
                var remap = new Dictionary<uint, uint>();
                var localVerts = new List<Vector3>();
                var localIndices = new List<uint>();

                for (int t = 0; t < triCount; ++t) {
                    int off = t * 32;
                    uint mask = BinaryPrimitives.ReadUInt32LittleEndian(triMesh.m_triangles.AsSpan(off + 28, 4));
                    if ((mask & LosCollisionBit) == 0) continue;

                    uint i0 = BinaryPrimitives.ReadUInt32LittleEndian(triMesh.m_triangles.AsSpan(off + 0, 4));
                    uint i1 = BinaryPrimitives.ReadUInt32LittleEndian(triMesh.m_triangles.AsSpan(off + 4, 4));
                    uint i2 = BinaryPrimitives.ReadUInt32LittleEndian(triMesh.m_triangles.AsSpan(off + 8, 4));
                    if (i0 >= (uint)vCount || i1 >= (uint)vCount || i2 >= (uint)vCount) continue;

                    var v0 = triMesh.m_88FCECD7[i0];
                    var v1 = triMesh.m_88FCECD7[i1];
                    var v2 = triMesh.m_88FCECD7[i2];
                    if (!IsFinite(v0) || !IsFinite(v1) || !IsFinite(v2)) continue;

                    uint MapVertex(uint origIdx, teVec3A v) {
                        if (!remap.TryGetValue(origIdx, out var mapped)) {
                            mapped = (uint)localVerts.Count;
                            remap[origIdx] = mapped;
                            localVerts.Add(new Vector3(v.X, v.Y, v.Z));
                        }
                        return mapped;
                    }

                    uint baseOff = (uint)verts.Count;
                    localIndices.Add(baseOff + MapVertex(i0, v0));
                    localIndices.Add(baseOff + MapVertex(i1, v1));
                    localIndices.Add(baseOff + MapVertex(i2, v2));
                }

                if (localIndices.Count > 0) {
                    verts.AddRange(localVerts);
                    indices.AddRange(localIndices);
                }
            } else if (includeConvexHulls && shape is STU_B3800E70 hull) {
                if (hull.m_88FCECD7 == null || hull.m_0674FD43 == null) continue;
                var hullVerts = hull.m_88FCECD7;
                var hullPlanes = hull.m_0674FD43;
                if (hullVerts.Length < 4 || hullPlanes.Length < 4) continue;
                bool allFinite = true;
                for (int i = 0; i < hullVerts.Length; ++i) {
                    if (!IsFinite(hullVerts[i])) {
                        allFinite = false;
                        break;
                    }
                }
                if (!allFinite) continue;

                var tris = TriangulateConvexFromPlanes(hullVerts, hullPlanes);
                if (tris.Count == 0) continue;

                uint baseOff = (uint)verts.Count;
                for (int i = 0; i < hullVerts.Length; ++i) {
                    var v = hullVerts[i];
                    verts.Add(new Vector3(v.X, v.Y, v.Z));
                }
                foreach (var (a, b, c) in tris) {
                    indices.Add(baseOff + (uint)a);
                    indices.Add(baseOff + (uint)b);
                    indices.Add(baseOff + (uint)c);
                }
            }
        }

        if (verts.Count == 0 || indices.Count < 3) return null;
        return new ModelCollisionMesh {
            Vertices = verts.ToArray(),
            Indices = indices.ToArray(),
        };
    }

    private static List<(int, int, int)> TriangulateConvexFromPlanes(teVec3[] verts, teVec4[] planes) {
        var tris = new List<(int, int, int)>();
        var dots = new double[verts.Length];

        foreach (var pl in planes) {
            double nx = pl.X, ny = pl.Y, nz = pl.Z, d = pl.W;
            if (!double.IsFinite(nx) || !double.IsFinite(ny) || !double.IsFinite(nz) || !double.IsFinite(d)) continue;
            double nlen = Math.Sqrt(nx * nx + ny * ny + nz * nz);
            if (nlen < 1e-6) continue;
            nx /= nlen; ny /= nlen; nz /= nlen; d /= nlen;

            double maxDot = double.NegativeInfinity, minDot = double.PositiveInfinity;
            for (int i = 0; i < verts.Length; ++i) {
                double val = nx * verts[i].X + ny * verts[i].Y + nz * verts[i].Z;
                dots[i] = val;
                if (val > maxDot) maxDot = val;
                if (val < minDot) minDot = val;
            }

            double target;
            if (Math.Abs(maxDot - d) < Math.Abs(maxDot + d) && Math.Abs(maxDot - d) < 0.05) {
                target = d;
            } else if (Math.Abs(maxDot + d) < 0.05) {
                target = -d;
            } else if (Math.Abs(minDot - d) < 0.05) {
                target = -d;
                nx = -nx; ny = -ny; nz = -nz;
                for (int i = 0; i < dots.Length; ++i) dots[i] = -dots[i];
            } else if (Math.Abs(minDot + d) < 0.05) {
                target = d;
                nx = -nx; ny = -ny; nz = -nz;
                for (int i = 0; i < dots.Length; ++i) dots[i] = -dots[i];
            } else {
                target = maxDot;
            }

            var faceIds = new List<int>();
            for (int i = 0; i < dots.Length; ++i) {
                if (Math.Abs(dots[i] - target) < 1e-2) faceIds.Add(i);
            }
            if (faceIds.Count < 3) continue;

            double fx = 0, fy = 0, fz = 0;
            foreach (int id in faceIds) {
                fx += verts[id].X; fy += verts[id].Y; fz += verts[id].Z;
            }
            fx /= faceIds.Count; fy /= faceIds.Count; fz /= faceIds.Count;

            double ax = Math.Abs(nx) < 0.9 ? 1.0 : 0.0;
            double ay = Math.Abs(nx) < 0.9 ? 0.0 : 1.0;
            double az = 0.0;
            double ux = ny * az - nz * ay;
            double uy = nz * ax - nx * az;
            double uz = nx * ay - ny * ax;
            double ulen = Math.Sqrt(ux * ux + uy * uy + uz * uz);
            if (ulen < 1e-8) continue;
            ux /= ulen; uy /= ulen; uz /= ulen;
            double bx = ny * uz - nz * uy;
            double by = nz * ux - nx * uz;
            double bz = nx * uy - ny * ux;

            faceIds.Sort((ia, ib) => {
                double angA = Math.Atan2(
                    (verts[ia].X - fx) * bx + (verts[ia].Y - fy) * by + (verts[ia].Z - fz) * bz,
                    (verts[ia].X - fx) * ux + (verts[ia].Y - fy) * uy + (verts[ia].Z - fz) * uz);
                double angB = Math.Atan2(
                    (verts[ib].X - fx) * bx + (verts[ib].Y - fy) * by + (verts[ib].Z - fz) * bz,
                    (verts[ib].X - fx) * ux + (verts[ib].Y - fy) * uy + (verts[ib].Z - fz) * uz);
                return angA.CompareTo(angB);
            });

            int v0 = faceIds[0];
            for (int k = 1; k < faceIds.Count - 1; ++k) {
                tris.Add((v0, faceIds[k], faceIds[k + 1]));
            }
        }

        return tris;
    }

    private static void AppendTransformed(
        List<Vector3> outVerts,
        List<uint> outIndices,
        ModelCollisionMesh mesh,
        teVec3 translation,
        teVec3 scale,
        teQuat rotation) {
        if (!IsFinite(translation) || !IsFinite(scale) ||
            !float.IsFinite(rotation.X) || !float.IsFinite(rotation.Y) || !float.IsFinite(rotation.Z) || !float.IsFinite(rotation.W)) {
            return;
        }
        var t = new Vector3(translation.X, translation.Y, translation.Z);
        var s = new Vector3(scale.X, scale.Y, scale.Z);
        var q = new Quaternion(rotation.X, rotation.Y, rotation.Z, rotation.W);
        float qLenSq = q.LengthSquared();
        q = qLenSq > 1e-12f ? Quaternion.Normalize(q) : Quaternion.Identity;

        uint baseOff = (uint)outVerts.Count;
        var srcVerts = mesh.Vertices;
        for (int i = 0; i < srcVerts.Length; ++i) {
            var scaled = srcVerts[i] * s;
            var world = Vector3.Transform(scaled, q) + t;
            outVerts.Add(world);
        }

        var srcIdx = mesh.Indices;
        for (int i = 0; i < srcIdx.Length; ++i) {
            outIndices.Add(baseOff + srcIdx[i]);
        }
    }

    private static void WriteOwtrAtomic(string destinationPath, List<Vector3> verts, List<uint> indices) {
        var dir = Path.GetDirectoryName(destinationPath);
        if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
        string tmp = destinationPath + $".tmp.{Environment.ProcessId}.{Guid.NewGuid():N}";
        try {
            using (var fs = new FileStream(tmp, FileMode.Create, FileAccess.Write, FileShare.None, 1 << 20))
            using (var bw = new BinaryWriter(fs)) {
                bw.Write((byte)'O');
                bw.Write((byte)'W');
                bw.Write((byte)'T');
                bw.Write((byte)'R');
                bw.Write(1u); // version 1
                bw.Write((uint)verts.Count);
                bw.Write((uint)(indices.Count / 3));

                for (int i = 0; i < verts.Count; ++i) {
                    var v = verts[i];
                    bw.Write(v.X);
                    bw.Write(v.Y);
                    bw.Write(v.Z);
                }
                for (int i = 0; i < indices.Count; ++i) {
                    bw.Write(indices[i]);
                }
            }
            File.Move(tmp, destinationPath, overwrite: true);
        } finally {
            if (File.Exists(tmp)) {
                try { File.Delete(tmp); } catch { }
            }
        }
    }

    private static bool IsFinite(teVec3A v) =>
        float.IsFinite(v.X) && float.IsFinite(v.Y) && float.IsFinite(v.Z);

    private static bool IsFinite(teVec3 v) =>
        float.IsFinite(v.X) && float.IsFinite(v.Y) && float.IsFinite(v.Z);

    public static string SanitizeMapName(string raw) {
        var decomposed = raw.Normalize(NormalizationForm.FormD);
        var sb = new StringBuilder(decomposed.Length);
        foreach (char c in decomposed) {
            if (CharUnicodeInfo.GetUnicodeCategory(c) != UnicodeCategory.NonSpacingMark) {
                sb.Append(c);
            }
        }
        var ascii = sb.ToString().Normalize(NormalizationForm.FormC).ToLowerInvariant();
        ascii = ascii.Replace("'", "").Replace("\u2019", "");
        ascii = Regex.Replace(ascii, @"[^a-z0-9]+", "_").Trim('_');
        return string.IsNullOrEmpty(ascii) ? "map" : ascii;
    }
}

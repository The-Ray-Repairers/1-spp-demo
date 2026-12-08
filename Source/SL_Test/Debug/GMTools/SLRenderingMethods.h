#pragma once

#include "SLGMToolConfig.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"

/** Shared order and captions for every GM method selector. IDs are safe directory names. */
namespace SLRenderingMethods
{
struct FMethod
{
    const TCHAR* Id;
    const TCHAR* Label;
    ESLComparisonAction Action;
    const TCHAR* UnavailableReason;
};

// The three Ray Repair networks. IDs stay as they were so existing renders/<Id> results still match:
// "Ours" is Direct (method 5), "KPN_Direct" is KPN (method 6), "Ours_Motion" is Motion (method 7).
// The full-resolution exports of the same networks are methods 8-10, with "_FullRes" IDs.
inline int32 GetDenoiserMethod(FName Id)
{
    if (Id == TEXT("Ours")) return 5;
    if (Id == TEXT("KPN_Direct")) return 6;
    if (Id == TEXT("Ours_Motion")) return 7;
    if (Id == TEXT("Ours_FullRes")) return 8;
    if (Id == TEXT("KPN_Direct_FullRes")) return 9;
    if (Id == TEXT("Ours_Motion_FullRes")) return 10;
    return 0;
}

/** Recurrent methods (Motion, 7 and 10) start from zero hidden state and need warm-up frames. */
inline bool IsRecurrentMethod(int32 Method)
{
    return Method == 7 || Method == 10;
}

/** Model setting of a Ray Repair method (5 Direct, 6 KPN, 7 Motion; 8-10 their full-resolution exports), or nullptr. */
inline const TCHAR* GetModelVariable(int32 Method)
{
    switch (Method)
    {
    case 5: return TEXT("SL.Denoiser.RayRepair.Model");
    case 6: return TEXT("SL.Denoiser.RayRepairKPN.Model");
    case 7: return TEXT("SL.Denoiser.RayRepairMotion.Model");
    case 8: return TEXT("SL.Denoiser.RayRepairFullRes.Model");
    case 9: return TEXT("SL.Denoiser.RayRepairKPNFullRes.Model");
    case 10: return TEXT("SL.Denoiser.RayRepairMotionFullRes.Model");
    default: return nullptr;
    }
}

/**
 * Whether the method's model asset exists. A path with {size} names one asset per resolution; it is
 * available if any size is imported (the pass reports a missing size when it runs).
 */
inline bool CheckModelAvailable(int32 Method, FText& Reason)
{
    Reason = FText::GetEmpty();
    const TCHAR* ModelVariable = GetModelVariable(Method);
    if (!ModelVariable) return true;
    const auto* Model = IConsoleManager::Get().FindConsoleVariable(ModelVariable);
    const FString Path = Model ? Model->GetString() : FString();
    if (Path.Contains(TEXT("{size}")))
    {
        TArray<FString> Packages;
        const FString Pattern = FPaths::GetCleanFilename(Path).Replace(TEXT("{size}"), TEXT("*"));
        const FString Folder = FPackageName::LongPackageNameToFilename(FPaths::GetPath(Path) + TEXT("/"));
        IFileManager::Get().FindFiles(Packages, *(Folder / (Pattern + FPackageName::GetAssetPackageExtension())), true, false);
        if (!Packages.IsEmpty()) return true;
    }
    else if (!Path.IsEmpty() && FPackageName::DoesPackageExist(FPackageName::ObjectPathToPackageName(Path)))
    {
        return true;
    }
    Reason = FText::FromString(TEXT("Neural model asset is missing: ") + Path);
    return false;
}

inline ESLGMRenderBackend GetBackend(const FMethod& Method)
{
    if (FString(Method.Id) == TEXT("OpenImageDenoise")) return ESLGMRenderBackend::OpenImageDenoise;
    if (Method.Action == ESLComparisonAction::SVGF) return ESLGMRenderBackend::SVGF;
    if (Method.Action == ESLComparisonAction::RR) return ESLGMRenderBackend::LumenDLSSRR;
    return ESLGMRenderBackend::PathTracing;
}

inline const TArray<FMethod>& Get()
{
    static const TArray<FMethod> Methods = {
        {TEXT("1SPP_Noisy"), TEXT("1spp"), ESLComparisonAction::Raw, TEXT("")},
        {TEXT("512SPP_GT"), TEXT("512spp"), ESLComparisonAction::Reference, TEXT("")},
        {TEXT("SVGF"), TEXT("SVGF"), ESLComparisonAction::SVGF, TEXT("")},
        {TEXT("DLSS"), TEXT("DLSS"), ESLComparisonAction::RR, TEXT("")},
        {TEXT("Ours"), TEXT("Direct"), ESLComparisonAction::ApplyProfile, TEXT("")},
        {TEXT("KPN_Direct"), TEXT("KPN"), ESLComparisonAction::ApplyProfile, TEXT("")},
        {TEXT("Ours_Motion"), TEXT("Motion"), ESLComparisonAction::ApplyProfile, TEXT("")},
        {TEXT("Ours_FullRes"), TEXT("Direct (full res)"), ESLComparisonAction::ApplyProfile, TEXT("")},
        {TEXT("KPN_Direct_FullRes"), TEXT("KPN (full res)"), ESLComparisonAction::ApplyProfile, TEXT("")},
        {TEXT("Ours_Motion_FullRes"), TEXT("Motion (full res)"), ESLComparisonAction::ApplyProfile, TEXT("")},
        {TEXT("OpenImageDenoise"), TEXT("Open Image Denoise"), ESLComparisonAction::ApplyProfile, TEXT("")}
    };
    return Methods;
}
}

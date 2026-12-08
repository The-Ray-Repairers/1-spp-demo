#include "Benchmark/SLMethodTiming.h"

#include "Benchmark/SLComparisonView.h"
#include "Benchmark/SLFlythroughSubsystem.h"
#include "Benchmark/SLGuideProbe.h"
#include "Debug/GMTools/SLRenderingMethods.h"
#include "SL_Test.h"
#include "SLDenoiser.h"
#include "SLNoiseFallbackViewExtension.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Camera/PlayerCameraManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RenderingThread.h"
#if WITH_EDITOR
#include "ShaderCompiler.h"
#endif

namespace SLMethodTiming
{
	constexpr int32 MinWarmUpFrames = 60;      // after shader compilation is idle; covers model load and DML session setup
	constexpr int32 BetweenFrames = 10;        // after restoring, so the previous method's resources are released
	constexpr double AccumulateTimeoutSeconds = 900.0;

	const TCHAR* BackendName(ESLGMRenderBackend Backend)
	{
		switch (Backend)
		{
		case ESLGMRenderBackend::SVGF: return TEXT("SVGF");
		case ESLGMRenderBackend::LumenDLSSRR: return TEXT("Lumen+DLSS-RR");
		case ESLGMRenderBackend::OpenImageDenoise: return TEXT("OIDN");
		default: return TEXT("PathTracing");
		}
	}

	bool ShadersCompiling()
	{
#if WITH_EDITOR
		return GShaderCompilingManager && GShaderCompilingManager->IsCompiling();
#else
		return false;
#endif
	}

	double Percentile(TArray<double> Values, double P)
	{
		if (Values.IsEmpty()) return 0.0;
		Values.Sort();
		const int32 Index = FMath::Clamp(FMath::CeilToInt(P * Values.Num()) - 1, 0, Values.Num() - 1);
		return Values[Index];
	}
}

static FAutoConsoleCommandWithWorldAndArgs GSLBenchmarkTimingCommand(
	TEXT("SL.Benchmark.Timing"),
	TEXT("SL.Benchmark.Timing [frames=300] [quit] [only=<id>+<id>...]: time every GM rendering method at the current camera\n")
	TEXT("(1spp, 512spp, SVGF, DLSS, Direct, KPN, Motion, their full-resolution exports, OIDN; IDs from SL.Flythrough.Methods).\n")
	TEXT("Writes Saved/Benchmark/MethodTiming_<map>_<time>.csv. 'quit' exits the game when done."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		auto* Timing = World ? World->GetSubsystem<USLMethodTimingSubsystem>() : nullptr;
		if (!Timing) { UE_LOG(LogSL_Test, Warning, TEXT("SL.Benchmark.Timing needs a game world.")); return; }
		int32 Frames = 300;
		bool bQuit = false;
		TArray<FString> Only;
		for (const FString& Arg : Args)
		{
			if (Arg.IsNumeric()) Frames = FMath::Max(10, FCString::Atoi(*Arg));
			else if (Arg.Equals(TEXT("quit"), ESearchCase::IgnoreCase)) bQuit = true;
			else if (Arg.StartsWith(TEXT("only="), ESearchCase::IgnoreCase))
			{
				// "+" as well as ",": -ExecCmds splits its commands on commas.
				const TCHAR* Separators[] = { TEXT(","), TEXT("+") };
				Arg.Mid(5).ParseIntoArray(Only, Separators, 2);
			}
		}
		if (!Timing->Start(Frames, bQuit, Only) && bQuit) FPlatformMisc::RequestExit(false, TEXT("SL.Benchmark.Timing"));
	}));

TStatId USLMethodTimingSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(USLMethodTimingSubsystem, STATGROUP_Tickables);
}

void USLMethodTimingSubsystem::Deinitialize()
{
	if (Phase != EPhase::Idle)
	{
		if (bApplied)
			if (auto* Flythrough = GetWorld()->GetSubsystem<USLFlythroughSubsystem>()) Flythrough->RestoreSettings();
		ReleaseViews();
		Phase = EPhase::Idle;
	}
	Super::Deinitialize();
}

bool USLMethodTimingSubsystem::Start(int32 InFrames, bool bInQuit, const TArray<FString>& OnlyIds)
{
	auto* Flythrough = GetWorld()->GetSubsystem<USLFlythroughSubsystem>();
	if (Phase != EPhase::Idle || !Flythrough || Flythrough->IsBusy())
	{
		UE_LOG(LogSL_Test, Warning, TEXT("SL.Benchmark.Timing: already running, or a flythrough is busy."));
		return false;
	}
	// Every method in GM order, or the listed ones in the order given (so a switch sequence can be reproduced).
	Queue.Reset();
	if (OnlyIds.IsEmpty())
	{
		for (int32 i = 0; i < Flythrough->Methods.Num(); ++i) Queue.Add(i);
	}
	for (const FString& Id : OnlyIds)
	{
		const int32 i = Flythrough->Methods.IndexOfByPredicate([&Id](const FSLFlythroughMethod& M) { return Id.Equals(M.Name, ESearchCase::IgnoreCase); });
		if (i != INDEX_NONE) { Queue.Add(i); }
		else { UE_LOG(LogSL_Test, Warning, TEXT("SL.Benchmark.Timing: unknown method %s (see SL.Flythrough.Methods)"), *Id); }
	}
	if (Queue.IsEmpty())
	{
		UE_LOG(LogSL_Test, Warning, TEXT("SL.Benchmark.Timing: no matching methods (see SL.Flythrough.Methods)."));
		return false;
	}
	Frames = InFrames;
	bQuit = bInQuit;
	QueueIndex = 0;
	Results.Reset();
	StartedAt = FDateTime::Now();
	UE_LOG(LogSL_Test, Display, TEXT("Timing: %d methods on %s, %d measured frames each"), Queue.Num(), *GetWorld()->GetMapName(), Frames);
	BeginMethod();
	return true;
}

void USLMethodTimingSubsystem::BeginMethod()
{
	auto* Flythrough = GetWorld()->GetSubsystem<USLFlythroughSubsystem>();
	const FSLFlythroughMethod& M = Flythrough->Methods[Queue[QueueIndex]];
	PhaseFrames = 0;
	FrameMs.Reset();
	bApplied = false;

	FText Reason;
	if (!Flythrough->IsMethodAvailable(Queue[QueueIndex], Reason))
	{
		EndMethod(TEXT("unavailable: ") + Reason.ToString());
		return;
	}
	if (!Flythrough->ApplyMethodSettings(M))
	{
		bApplied = true;
		EndMethod(TEXT("could not apply: ") + Flythrough->MetricsStatus);
		return;
	}
	bApplied = true;
	// The same main-view extension the flythrough uses: reference accumulation, engine denoiser for SVGF/OIDN.
	View = FSceneViewExtensions::NewExtension<FSLComparisonView>(GetWorld());
	View->bReference = M.bAccumulate;
	View->DenoiserOverride = (M.Backend == ESLGMRenderBackend::SVGF || M.Backend == ESLGMRenderBackend::OpenImageDenoise) ? 1 : 0;
	View->bAdvancePathTracingSeed = M.Backend == ESLGMRenderBackend::SVGF;
	View->bResetHistory.Store(true);
	View->bResetAccumulation.Store(true);
	UE_LOG(LogSL_Test, Display, TEXT("Timing: %s (%s, backend %s, SL.Denoiser.Method %d)"), *M.Name, *M.DisplayName,
		SLMethodTiming::BackendName(M.Backend), M.DenoiserMethod);
	Phase = EPhase::WarmUp;
}

void USLMethodTimingSubsystem::Tick(float DeltaTime)
{
	auto* Flythrough = GetWorld()->GetSubsystem<USLFlythroughSubsystem>();
	if (!Flythrough || Queue.IsEmpty()) { Phase = EPhase::Idle; return; }
	const FSLFlythroughMethod& M = Flythrough->Methods[Queue[QueueIndex]];
	const double Now = FPlatformTime::Seconds();

	switch (Phase)
	{
	case EPhase::WarmUp:
		if (SLMethodTiming::ShadersCompiling()) { PhaseFrames = 0; break; }
		if (++PhaseFrames < FMath::Max(SLMethodTiming::MinWarmUpFrames, M.WarmUpFrames + 30)) break;
		PhaseFrames = 0;
		LastTime = StartTime = Now;
		if (M.bAccumulate)
		{
			FlushRenderingCommands();
			View->Samples.Store(0);
			View->bResetAccumulation.Store(true);
			Phase = EPhase::Accumulate;
		}
		else
		{
			Phase = EPhase::Measure;
		}
		break;

	case EPhase::Measure:
		FrameMs.Add((Now - LastTime) * 1000.0);
		LastTime = Now;
		if (++PhaseFrames >= Frames) EndMethod(FString());
		break;

	case EPhase::Accumulate:
		FrameMs.Add((Now - LastTime) * 1000.0);
		LastTime = Now;
		++PhaseFrames;
		if (int32(View->Samples.Load()) >= M.SPP) EndMethod(FString());
		else if (Now - StartTime > SLMethodTiming::AccumulateTimeoutSeconds) EndMethod(TEXT("accumulation timed out"));
		break;

	case EPhase::Between:
		if (++PhaseFrames < SLMethodTiming::BetweenFrames) break;
		if (++QueueIndex >= Queue.Num()) Finish();
		else BeginMethod();
		break;

	default:
		break;
	}
}

void USLMethodTimingSubsystem::EndMethod(const FString& InNote)
{
	auto* Flythrough = GetWorld()->GetSubsystem<USLFlythroughSubsystem>();
	const FSLFlythroughMethod& M = Flythrough->Methods[Queue[QueueIndex]];
	FResult R;
	R.Id = M.Name;
	R.Label = M.DisplayName;
	R.Backend = SLMethodTiming::BackendName(M.Backend);
	R.DenoiserMethod = M.DenoiserMethod;
	R.Note = InNote;
	R.Frames = FrameMs.Num();
	if (R.Frames > 0)
	{
		double Sum = 0.0;
		for (double V : FrameMs) Sum += V;
		R.MeanMs = Sum / R.Frames;
		R.MedianMs = SLMethodTiming::Percentile(FrameMs, 0.5);
		R.P95Ms = SLMethodTiming::Percentile(FrameMs, 0.95);
		if (M.bAccumulate)
		{
			R.ConvergeMs = Sum;
			R.Samples = View ? View->Samples.Load() : 0;
		}
	}
	// A neural method that passed the noisy frame through did not time the network.
	if (InNote.IsEmpty() && SLIsRayRepairMethod(M.DenoiserMethod))
	{
		bool bProblem = false;
		const FString Status = static_cast<FSLDenoiserRayRepair*>(GetDenoiserForMethod(static_cast<ESLDenoiserMethod>(M.DenoiserMethod)))->GetStatus(bProblem);
		if (bProblem) R.Note = TEXT("network not running: ") + Status.Replace(TEXT("\n"), TEXT(" "));
	}
	if (M.bAccumulate)
	{
		UE_LOG(LogSL_Test, Display, TEXT("Timing result: %s %d spp in %.0f ms (%d frames, %.2f ms/frame)%s%s"), *R.Id, R.Samples, R.ConvergeMs,
			R.Frames, R.MeanMs, R.Note.IsEmpty() ? TEXT("") : TEXT(" - "), *R.Note);
	}
	else
	{
		UE_LOG(LogSL_Test, Display, TEXT("Timing result: %s mean %.2f ms, median %.2f ms, p95 %.2f ms over %d frames%s%s"), *R.Id, R.MeanMs,
			R.MedianMs, R.P95Ms, R.Frames, R.Note.IsEmpty() ? TEXT("") : TEXT(" - "), *R.Note);
	}
	Results.Add(MoveTemp(R));

	if (bApplied) Flythrough->RestoreSettings();
	bApplied = false;
	ReleaseViews();
	PhaseFrames = 0;
	Phase = EPhase::Between;
}

void USLMethodTimingSubsystem::ReleaseViews()
{
	if (View) { FlushRenderingCommands(); View.Reset(); FlushRenderingCommands(); }
	if (auto* Flythrough = GetWorld()->GetSubsystem<USLFlythroughSubsystem>())
	{
		if (Flythrough->GuideView) { FlushRenderingCommands(); Flythrough->GuideView.Reset(); FlushRenderingCommands(); }
		if (Flythrough->SoftwareFallbackView) { FlushRenderingCommands(); Flythrough->SoftwareFallbackView.Reset(); FlushRenderingCommands(); }
	}
}

void USLMethodTimingSubsystem::Finish()
{
	Phase = EPhase::Idle;
	const FString Map = GetWorld()->GetMapName();
	// Read at the end: a BugItGo in the same -ExecCmds only moves the camera on a later frame.
	FVector CameraLocation = FVector::ZeroVector;
	FRotator CameraRotation = FRotator::ZeroRotator;
	if (const APlayerController* PC = GetWorld()->GetFirstPlayerController(); PC && PC->PlayerCameraManager)
	{
		CameraLocation = PC->PlayerCameraManager->GetCameraLocation();
		CameraRotation = PC->PlayerCameraManager->GetCameraRotation();
	}
	UE_LOG(LogSL_Test, Display, TEXT("Timing: camera at %s rotation %s"), *CameraLocation.ToString(), *CameraRotation.ToString());
	FString Csv = FString::Printf(TEXT("# camera %s rotation %s\n"), *CameraLocation.ToString(), *CameraRotation.ToString())
		+ TEXT("map,method_id,label,backend,denoiser_method,frames,mean_ms,median_ms,p95_ms,fps,converge_ms,samples,note\n");
	UE_LOG(LogSL_Test, Display, TEXT("Timing summary for %s:"), *Map);
	for (const FResult& R : Results)
	{
		Csv += FString::Printf(TEXT("%s,%s,\"%s\",%s,%d,%d,%.3f,%.3f,%.3f,%.2f,%.1f,%u,\"%s\"\n"), *Map, *R.Id, *R.Label, *R.Backend,
			R.DenoiserMethod, R.Frames, R.MeanMs, R.MedianMs, R.P95Ms, R.MeanMs > 0.0 ? 1000.0 / R.MeanMs : 0.0, R.ConvergeMs, R.Samples,
			*R.Note.Replace(TEXT("\""), TEXT("'")));
		UE_LOG(LogSL_Test, Display, TEXT("  %-22s %9.2f ms mean %9.2f ms median%s"), *R.Label, R.MeanMs, R.MedianMs,
			R.ConvergeMs > 0.0 ? *FString::Printf(TEXT("  (%u spp in %.0f ms)"), R.Samples, R.ConvergeMs) : *R.Note);
	}
	const FString Path = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Benchmark")
		/ FString::Printf(TEXT("MethodTiming_%s_%s.csv"), *Map, *StartedAt.ToString(TEXT("%Y%m%d_%H%M%S"))));
	const bool bSaved = FFileHelper::SaveStringToFile(Csv, *Path);
	UE_LOG(LogSL_Test, Display, TEXT("Timing: %s %s"), bSaved ? TEXT("wrote") : TEXT("FAILED to write"), *Path);
	if (bQuit) FPlatformMisc::RequestExit(false, TEXT("SL.Benchmark.Timing"));
}

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "SLMethodTiming.generated.h"

class FSLComparisonView;

/**
 * SL.Benchmark.Timing [frames] [quit] [only=<id>+<id>...]  (listed methods run in that order)
 *
 * Average frame time of each GM rendering method (SLRenderingMethods: 1spp, 512spp, SVGF, DLSS, Direct, KPN,
 * Motion, their full-resolution exports, OIDN) at the current camera, in any level. No Flythrough Scenario is
 * needed. Each method is set up exactly as the flythrough benchmark sets it up (USLFlythroughSubsystem::
 * ApplyMethodSettings), runs until shader compilation is idle plus a warm-up, then:
 *   - 1-sample methods: wall-clock time of the next [frames] frames (default 300); mean, median, p95.
 *   - 512spp: wall-clock time from an accumulation reset until the path tracer reports 512 samples.
 * Wall-clock time is the measure because the frame is GPU-bound and the NNE/DirectML work is not inside UE's
 * GPU timers. Results go to the log and to Saved/Benchmark/MethodTiming_<map>_<time>.csv; "quit" exits when done.
 */
UCLASS()
class USLMethodTimingSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual bool IsTickable() const override { return Phase != EPhase::Idle; }
	virtual bool IsTickableWhenPaused() const override { return true; }
	virtual TStatId GetStatId() const override;

	bool Start(int32 InFrames, bool bInQuit, const TArray<FString>& OnlyIds);
	bool IsRunning() const { return Phase != EPhase::Idle; }

private:
	enum class EPhase : uint8 { Idle, WarmUp, Measure, Accumulate, Between };

	struct FResult
	{
		FString Id, Label, Backend, Note;
		int32 DenoiserMethod = 0;
		int32 Frames = 0;
		double MeanMs = 0.0, MedianMs = 0.0, P95Ms = 0.0, ConvergeMs = 0.0;
		uint32 Samples = 0;
	};

	void BeginMethod();
	void EndMethod(const FString& Note);
	void Finish();
	void ReleaseViews();

	EPhase Phase = EPhase::Idle;
	TArray<int32> Queue;          // indices into USLFlythroughSubsystem::Methods
	int32 QueueIndex = 0;
	int32 Frames = 300;
	bool bQuit = false;
	bool bApplied = false;

	int32 PhaseFrames = 0;
	double LastTime = 0.0;
	double StartTime = 0.0;
	TArray<double> FrameMs;
	TSharedPtr<FSLComparisonView, ESPMode::ThreadSafe> View;
	TArray<FResult> Results;
	FDateTime StartedAt;
};

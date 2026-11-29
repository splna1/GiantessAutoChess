// N1 reward offer (document/176): Economy.json "rewardOffer" - three free item choices at the start of
// every preparation. The offer is rolled per player, costs nothing (price 0), cannot be refreshed or
// frozen, and expires at the end of the round. The AI simply takes the first choice.

#include "TreadM1MatchController.h"

namespace
{
	const TCHAR* PoolTierNamesForReward[] = {TEXT("I"), TEXT("II"), TEXT("III"), TEXT("IV"), TEXT("V"), TEXT("VI")};
}

int32 ATreadM1MatchController::RewardTierCap(const FTreadM1PlayerState& Player) const
{
	if (!PactData.IsValid()) return 1;
	const FTreadN1Economy& Economy = PactData->Economy;
	return FMath::Clamp(Player.Level + Economy.RewardTierOffset, 1, FMath::Max(1, Economy.RewardMaxTier));
}

void ATreadM1MatchController::RollRewardOffer(FTreadM1PlayerState& Player)
{
	Player.RewardOffer.Reset();
	Player.bRewardClaimed = false;
	if (!PactData.IsValid() || !PactData->bLoaded || !PactData->Economy.bLoaded) return;

	const int32 Count = FMath::Clamp(PactData->Economy.RewardCount, 0, 8);
	if (Count <= 0) return;
	const int32 Cap = RewardTierCap(Player);

	TArray<const FTreadM2Item*> Pool;
	for (const FTreadM2Item& Item : PactData->Items)
	{
		if (Item.ItemId.IsEmpty() || Item.bSpell) continue;
		if (Item.Tier < 1 || Item.Tier > Cap) continue;
		Pool.Add(&Item);
	}
	for (int32 Pick = 0; Pick < Count && Pool.Num() > 0; ++Pick)
	{
		const int32 Index = RandomStream.RandRange(0, Pool.Num() - 1);
		Player.RewardOffer.Add(Pool[Index]->ItemId);
		Pool.RemoveAt(Index);
	}
	SyncRandomState();
}

FTreadM1CommandResult ATreadM1MatchController::ChooseReward(const FString& PlayerId, int32 Index,
	const FString& RequestId)
{
	FTreadM1CommandResult CachedResult;
	if (TryGetProcessedRequest(RequestId, CachedResult))
	{
		return CachedResult;
	}
	if (MatchState.Phase != ETreadM1Phase::Preparation)
	{
		return Reject(ETreadM1RejectReason::InvalidPhase, RequestId);
	}
	FTreadM1PlayerState* Player = FindPlayer(PlayerId);
	if (!Player || Player->bIsEliminated)
	{
		return Reject(ETreadM1RejectReason::PlayerEliminated, RequestId);
	}
	if (Player->bRewardClaimed || !Player->RewardOffer.IsValidIndex(Index))
	{
		return Reject(ETreadM1RejectReason::RewardUnavailable, RequestId);
	}
	const FString ItemId = Player->RewardOffer[Index];
	const FTreadM2Item* Item = PactData.IsValid() ? PactData->FindItem(ItemId) : nullptr;
	if (!Item)
	{
		return Reject(ETreadM1RejectReason::ItemUnavailable, RequestId);
	}
	Player->EquipmentIds.Add(Item->ItemId);
	Player->bRewardClaimed = true;
	RecordTraitLog(*Player, ETreadM2Trigger::Passive, TEXT("RewardOffer"), nullptr, Item->ItemId,
		TEXT("ChooseReward"), FString(), 1, 0, false, TEXT("applied"), Item->DisplayName);
	RefreshScoutSnapshots();
	OnStateChanged.Broadcast();
	return Accept(RequestId);
}

// ---------------------------------------------------------------------------------------------------------------------
// document/251: three-copy merge reward (Stronghold-Protocol rule, data only, no code taken from the GPL repository).
// Every combine of three copies earns one free offer: three different operators of tier min(调度中心 + 1, 6), each
// drawn with weight = copies left in the shared pool; a tier that runs short is topped up from the tier below.
// Offers queue (one shown at a time), never expire with the round, and are claimed with ChooseUnitReward; the
// claimed operator arrives through GrantUnitToPlayer, so it can trigger another combine (and another reward).

int32 ATreadM1MatchController::UnitRewardTier(const FTreadM1PlayerState& Player) const
{
	return FMath::Clamp(Player.Level + 1, 1, 6);
}

void ATreadM1MatchController::QueueUnitReward(FTreadM1PlayerState& Player)
{
	++Player.UnitRewardsQueued;
	++Player.UnitRewardsEarned;
	RollUnitRewardOffer(Player);
}

void ATreadM1MatchController::RollUnitRewardOffer(FTreadM1PlayerState& Player)
{
	if (Player.UnitRewardOffer.Num() > 0 || Player.UnitRewardsQueued <= 0) return;
	const int32 TopTier = UnitRewardTier(Player);
	TSet<FString> Picked;
	for (int32 Tier = TopTier; Tier >= 1 && Player.UnitRewardOffer.Num() < 3; --Tier)
	{
		const FString TierName = PoolTierNamesForReward[FMath::Clamp(Tier, 1, 6) - 1];
		while (Player.UnitRewardOffer.Num() < 3)
		{
			int32 Total = 0;
			TArray<TPair<const FTreadM1PoolBalance*, int32>> Weighted;
			for (const FTreadM1PoolBalance& Balance : MatchState.PoolLedger.Balances)
			{
				if (Balance.OperatorTier != TierName || Balance.PoolCopiesAvailable <= 0 || Picked.Contains(Balance.CharacterId)) continue;
				Total += Balance.PoolCopiesAvailable;
				Weighted.Emplace(&Balance, Total);
			}
			if (Total <= 0) break;
			const int32 Roll = RandomStream.RandRange(1, Total);
			for (const TPair<const FTreadM1PoolBalance*, int32>& Entry : Weighted)
			{
				if (Roll > Entry.Value) continue;
				Picked.Add(Entry.Key->CharacterId);
				Player.UnitRewardOffer.Add(Entry.Key->CharacterId);
				break;
			}
		}
	}
	Player.UnitRewardTier = TopTier;
	SyncRandomState();
	RecordTraitLog(Player, ETreadM2Trigger::Combine, TEXT("MergeReward"), nullptr, TEXT("merge-reward"), TEXT("UnitRewardOffer"),
		FString(), Player.UnitRewardOffer.Num(), 0, false, Player.UnitRewardOffer.Num() > 0 ? TEXT("applied") : TEXT("skipped:pool-empty"),
		FString::Join(Player.UnitRewardOffer, TEXT(",")));
	if (Player.UnitRewardOffer.Num() == 0)
	{
		// Nothing left in any tier: drop this reward instead of blocking the queue.
		--Player.UnitRewardsQueued;
	}
}

FTreadM1CommandResult ATreadM1MatchController::ChooseUnitReward(const FString& PlayerId, int32 Index, const FString& RequestId)
{
	FTreadM1CommandResult CachedResult;
	if (TryGetProcessedRequest(RequestId, CachedResult))
	{
		return CachedResult;
	}
	if (MatchState.Phase != ETreadM1Phase::Preparation)
	{
		return Reject(ETreadM1RejectReason::InvalidPhase, RequestId);
	}
	FTreadM1PlayerState* Player = FindPlayer(PlayerId);
	if (!Player || Player->bIsEliminated)
	{
		return Reject(ETreadM1RejectReason::PlayerEliminated, RequestId);
	}
	if (!Player->UnitRewardOffer.IsValidIndex(Index))
	{
		return Reject(ETreadM1RejectReason::UnitRewardUnavailable, RequestId);
	}
	if (Player->BenchUnits.Num() >= MatchState.Rules.MaxBenchSlots)
	{
		return Reject(ETreadM1RejectReason::BenchFull, RequestId);
	}
	const FString CharacterId = Player->UnitRewardOffer[Index];
	// Clear the shown offer before the grant: the grant may combine and queue the next reward.
	Player->UnitRewardOffer.Reset();
	Player->UnitRewardsQueued = FMath::Max(0, Player->UnitRewardsQueued - 1);
	const FString PlayerKey = Player->PlayerId;
	if (!GrantUnitToPlayer(*Player, CharacterId, TEXT("merge-reward"), ETreadM2Trigger::Acquire, 0))
	{
		// Pool ran dry between the roll and the claim: give the reward back and re-roll.
		FTreadM1PlayerState* Again = FindPlayer(PlayerKey);
		if (Again)
		{
			++Again->UnitRewardsQueued;
			RollUnitRewardOffer(*Again);
		}
		return Reject(ETreadM1RejectReason::UnitRewardUnavailable, RequestId);
	}
	if (FTreadM1PlayerState* After = FindPlayer(PlayerKey))
	{
		++After->UnitRewardsClaimed;
		RollUnitRewardOffer(*After);
	}
	RefreshScoutSnapshots();
	OnStateChanged.Broadcast();
	return Accept(RequestId);
}

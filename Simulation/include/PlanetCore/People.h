// The NPCs: people with early-human bodies and needs, a small brain each, and no knowledge of
// the world. What they do comes from three things, all of which change over time:
//
//   Instincts  the brain wiring they are born with, passed from both parents with small mutations.
//   Learning   each NPC adjusts its own choices by what made it feel better or worse that day.
//   Culture    NPCs copy the habits of camp mates who are doing well, and children copy their carers.
//
// People live in camps (bands). Each day every adult decides for itself what to do; the camp
// moves on when food or water runs low, heading for the best place its scouts have found, and
// splits when it grows too big. Small camps that meet merge.
//
// Plain C++ with no Unreal dependencies, stepped once per simulated day after the Ecosystem.
#pragma once

#include "Archive.h"
#include "Ecosystem.h"
#include "Hominins.h"
#include "Beliefs.h"
#include "Crops.h"
#include "Diseases.h"
#include "Inventions.h"
#include "Minds.h"
#include "Parallel.h"
#include "Polities.h"
#include "Random.h"
#include "Skills.h"

#include <algorithm>
#include <array>
#include <numeric>
#include <cctype>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iterator>
#include <memory>
#include <mutex>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <map>
#include <vector>

namespace earth
{

constexpr int kBrainInputs = 18;
constexpr int kBrainHidden = 12; // Hidden neurons the first people are born with; brains can grow or shrink from there.
constexpr int kBrainActions = 11;
// Brains saved before version 59 had 16 senses (the constant last, at 15) and 8 actions.
constexpr int kOldInputs = 16, kOldActions = 8;
inline int OldInputSlot(int I) { return I < kOldInputs - 1 ? I : kBrainInputs - 1; }
// Widens a row-major table saved with OldW columns to NewW; Senses: columns are senses (the constant moves last).
template <class T>
void WidenRows(std::vector<T>& V, int OldW, int NewW, bool Senses, T Fill = T{})
{
	const size_t Rows = V.size() / static_cast<size_t>(OldW);
	std::vector<T> W(Rows * static_cast<size_t>(NewW), Fill);
	for (size_t r = 0; r < Rows; ++r)
		for (int c = 0; c < OldW; ++c) W[r * static_cast<size_t>(NewW) + static_cast<size_t>(Senses ? OldInputSlot(c) : c)] = V[r * static_cast<size_t>(OldW) + static_cast<size_t>(c)];
	V.swap(W);
}
// Reads a fixed array that had OldN entries before version 59 (the rest take Fill), or the whole array.
template <class A, class T, size_t N>
void IoGrown(A& Ar, std::array<T, N>& X, int OldN, bool Senses, T Fill = T{})
{
	if (!(Ar.IsReading() && Ar.Version < 59)) { Ar.Io(X); return; }
	std::vector<T> Old(static_cast<size_t>(OldN));
	for (T& E : Old) Ar.Io(E);
	X.fill(Fill);
	for (int i = 0; i < OldN; ++i) X[static_cast<size_t>(Senses ? OldInputSlot(i) : i)] = Old[static_cast<size_t>(i)];
}

enum class Action : int
{
	Forage,
	Hunt,
	Drink,
	Rest,
	ShareFood,
	Explore,
	Hide,
	Socialize,
	Teach,
	Trade,
	Fight
};

inline const char* ActionName(int A)
{
	static const char* Names[kBrainActions] = {"Forage", "Hunt", "Drink", "Rest", "Share food", "Explore", "Hide", "Socialize", "Teach", "Trade", "Fight"};
	return (A >= 0 && A < kBrainActions) ? Names[A] : "?";
}

inline const char* InputName(int I)
{
	static const char* Names[kBrainInputs] = {"Hunger", "Thirst", "Tiredness", "Fear", "Loneliness", "Urge to mate",
		"Plants here", "Game here", "Water here", "Season", "Age", "Health", "Band size", "Food carried", "Hunting skill", "Strangers near", "Leader's standing", "Always on"};
	return (I >= 0 && I < kBrainInputs) ? Names[I] : "?";
}

// Which brain region hears each sense: 0 hypothalamus (body needs), 1 amygdala (fear), 2 social cortex, 3 sensory
// cortex (the world around), 4 brainstem (age, health, arousal). Region 5, prefrontal, hears them all.
inline constexpr int kInputRegion[kBrainInputs] = {0, 0, 0, 1, 2, 0, 3, 3, 3, 3, 4, 4, 2, 3, 3, 1, 2, 4};
inline constexpr int kPrefrontal = 5;
inline constexpr float kMaxInbornWeight = 3.0f; // Beyond this a neuron is stuck fully on or off whatever it senses (the first instincts use 3).
inline constexpr float kMaxInbornBias = 1.5f;   // Output leanings: a habit, never so strong that no need can overrule it.
inline constexpr float kMaxInbornPull = 4.0f;   // Total inborn pull towards any one action, over all neurons.

// What an NPC is born with: both layers of the brain plus three learning traits. The number of
// hidden neurons can change from parent to child, with no upper limit.
struct Genome
{
	std::vector<float> W1 = std::vector<float>(kBrainHidden * kBrainInputs, 0.0f); // [hidden * input]
	std::vector<float> B1 = std::vector<float>(kBrainHidden, 0.0f);
	std::vector<float> W2 = std::vector<float>(kBrainHidden * kBrainActions, 0.0f); // [hidden * action]
	std::array<float, kBrainActions> B2{};
	float LearningRate = 0.05f; // How strongly a good or bad day changes later choices.
	float Curiosity = 0.6f;     // How often it tries something other than its favourite choice.
	float Imitation = 0.1f;     // How often it copies a successful camp mate.
	float Kindness = 0.5f;      // Personality: how much of what it carries it gives when it shares.
	std::vector<uint8_t> Region = std::vector<uint8_t>(kBrainHidden, kPrefrontal); // Each neuron's region, which decides the senses it is wired to.

	int Hidden() const { return static_cast<int>(B1.size()); }

	// A neuron hears only its own region's senses (prefrontal neurons hear all), and no inborn weight runs to saturation.
	void Mask()
	{
		for (int h = 0; h < Hidden(); ++h)
			for (int i = 0; i < kBrainInputs; ++i)
			{
				float& W = W1[static_cast<size_t>(h) * kBrainInputs + i];
				W = Region[static_cast<size_t>(h)] == kPrefrontal || kInputRegion[i] == Region[static_cast<size_t>(h)] ? std::clamp(W, -kMaxInbornWeight, kMaxInbornWeight) : 0.0f;
			}
		for (float& W : B1) W = std::clamp(W, -kMaxInbornWeight, kMaxInbornWeight);
		for (float& W : W2) W = std::clamp(W, -kMaxInbornWeight, kMaxInbornWeight);
		for (float& W : B2) W = std::clamp(W, -kMaxInbornBias, kMaxInbornBias);
		// Like learning, evolution can't wire any one action so strongly that it outvotes the drives.
		for (int a = 0; a < kBrainActions; ++a)
		{
			float Pull = std::abs(B2[static_cast<size_t>(a)]);
			for (int h = 0; h < Hidden(); ++h) Pull += std::abs(W2[static_cast<size_t>(h) * kBrainActions + a]);
			if (Pull <= kMaxInbornPull) continue;
			const float K = kMaxInbornPull / Pull;
			B2[static_cast<size_t>(a)] *= K;
			for (int h = 0; h < Hidden(); ++h) W2[static_cast<size_t>(h) * kBrainActions + a] *= K;
		}
	}
	// For brains from before regions were inborn: each neuron joins the region whose senses drive it most.
	void AssignRegions()
	{
		Region.assign(static_cast<size_t>(Hidden()), kPrefrontal);
		for (int h = 0; h < Hidden(); ++h)
		{
			std::array<float, kPrefrontal> Pull{};
			for (int i = 0; i < kBrainInputs - 1; ++i) Pull[kInputRegion[i]] += std::abs(W1[static_cast<size_t>(h) * kBrainInputs + i]);
			Region[static_cast<size_t>(h)] = static_cast<uint8_t>(std::max_element(Pull.begin(), Pull.end()) - Pull.begin());
		}
		Mask();
	}

	template <class A>
	void Serialize(A& Ar)
	{
		Ar.Io(W1);
		Ar.Io(B1);
		Ar.Io(W2);
		IoGrown(Ar, B2, kOldActions, false, -1.5f); // Teaching, trading and fighting start out as faint urges.
		if (Ar.IsReading() && Ar.Version < 59) WidenRows(W1, kOldInputs, kBrainInputs, true), WidenRows(W2, kOldActions, kBrainActions, false);
		Ar.Io(LearningRate);
		Ar.Io(Curiosity);
		Ar.Io(Imitation);
		if (Ar.Version >= 6) Ar.Io(Kindness);
		if (Ar.Version >= 56) Ar.Io(Region);
		else if (Ar.IsReading()) AssignRegions();
		if (Ar.IsReading()) Mask(); // The living get the current limits too, not only the newborn (idempotent).
	}

	// Adds a hidden neuron that starts out with weak, random connections.
	void AddNeuron(Rng& Dice)
	{
		Region.push_back(static_cast<uint8_t>(Dice.Next() % (kPrefrontal + 1)));
		for (int i = 0; i < kBrainInputs; ++i) W1.push_back(static_cast<float>(Dice.Gaussian()) * 0.5f);
		B1.push_back(static_cast<float>(Dice.Gaussian()) * 0.5f);
		for (int a = 0; a < kBrainActions; ++a) W2.push_back(static_cast<float>(Dice.Gaussian()) * 0.2f);
	}

	void RemoveNeuron(int H)
	{
		W1.erase(W1.begin() + H * kBrainInputs, W1.begin() + (H + 1) * kBrainInputs);
		B1.erase(B1.begin() + H);
		Region.erase(Region.begin() + H);
		W2.erase(W2.begin() + H * kBrainActions, W2.begin() + (H + 1) * kBrainActions);
	}
};

// A remembered moment: what was sensed, what was done and how much better or worse it went than expected.
struct Episode
{
	double AgeDays = 0.0; // How old the person was.
	int8_t Act = 0;
	float Value = 0.0f;    // Reward prediction error at the time.
	float Strength = 0.0f; // Fades with time; strong feelings write it deeper, sleep replay strengthens it.
	uint16_t Replays = 0;
	std::array<int8_t, kBrainInputs> Cue{}; // The senses, in hundredths.

	template <class A>
	void Serialize(A& Ar) { Ar.Io(AgeDays), Ar.Io(Act), Ar.Io(Value), Ar.Io(Strength), Ar.Io(Replays), IoGrown(Ar, Cue, kOldInputs, true, int8_t{0}); }
};
inline constexpr int kEpisodes = 6;
enum BrainCondition : uint16_t { Epilepsy = 1, Depression = 2, Ptsd = 4, Dementia = 8, BrainInjury = 16, Encephalitis = 32, AlcoholAddiction = 64, DrugAddiction = 128 };
inline constexpr int kBrainConditions = 7; // Drug addiction, added later, is counted on its own so CSV columns keep their places.
inline constexpr int kDrugs = 4;
inline const char* DrugName(int K)
{
	static const char* Names[kDrugs] = {"tobacco", "caffeine", "opium", "cannabis"};
	return K >= 0 && K < kDrugs ? Names[K] : "";
}
inline const char* BrainConditionName(int Bit)
{
	static const char* Names[kBrainConditions] = {"epilepsy", "depression", "ptsd", "dementia", "brain injury", "encephalitis", "alcohol addiction"};
	return Bit >= 0 && Bit < kBrainConditions ? Names[Bit] : "";
}

struct Npc
{
	uint32_t Id = 0;
	uint32_t Mother = 0;
	uint32_t Father = 0;
	int Generation = 0;
	bool Female = false;
	double Lat = 0.0; // Where the NPC is today: in camp, or out scouting.
	double Lon = 0.0;
	double AgeDays = 0.0;
	int Camp = 0; // Camp id.

	// Needs and state, 0..1.
	float Energy = 0.8f; // Food in the body; 0 is starving.
	float Water = 0.8f;  // 0 is dying of thirst.
	float Fatigue = 0.2f;
	float Health = 1.0f;
	float Fear = 0.0f;
	float Loneliness = 0.0f;
	float SocialNeed = 0.0f;

	float CarriedKg = 0.0f;
	float HuntSkill = 0.2f;
	float ForageSkill = 0.5f;
	float Heading = 0.0f;
	float OffsetLat = 0.0f; // Where in camp this NPC sits, so markers don't overlap.
	float OffsetLon = 0.0f;

	double PregnantDays = -1.0; // -1 when not pregnant.
	double LastBirthDay = -1e9;
	uint32_t BabyFather = 0;
	std::shared_ptr<const Genome> BabyFatherGenes;
	int Children = 0;

	// Brain: inborn wiring plus what this NPC has learned in its own life (added to the output layer).
	std::shared_ptr<const Genome> Genes;
	std::vector<float> LearnedW2 = std::vector<float>(kBrainHidden * kBrainActions, 0.0f);
	std::array<float, kBrainActions> LearnedB2{};

	// The last decision, kept so it can be shown.
	std::array<float, kBrainInputs> LastInputs{};
	float Shortfall = 1.0f; // How far food on hand and in the band's store falls short of two months' needs (0 to 1); seen by planning. Not saved.
	std::vector<float> LastHidden = std::vector<float>(kBrainHidden, 0.0f);
	std::array<float, kBrainActions> LastChoice{}; // Probability of each action.
	int LastAction = static_cast<int>(Action::Rest);
	std::array<int, kBrainActions> ActionCounts{};
	float LastRpe = 0.0f; // Reward prediction error of the last lesson (like a dopamine burst or dip); not saved.
	// Neuromodulators, 0..1 with 0.5 as the resting level, where they change nothing (see Modulate):
	// dopamine (tonic, the running sense of how much better things are going than expected) drives effort and learning;
	// serotonin (mood, slow) brings patience and generosity; cortisol (stress) makes for hiding and blunts learning;
	// noradrenaline (arousal, fast) sharpens choices; oxytocin (bonding) draws people to share and seek company.
	float Dopamine = 0.5f, Serotonin = 0.5f, Cortisol = 0.5f, Noradrenaline = 0.5f, Oxytocin = 0.5f;
	// Memory: a few vivid episodes (hippocampus), recalled when the senses match, and the last actions held in mind (not saved).
	std::vector<Episode> Episodes;
	std::array<int8_t, 9> Held{};
	int HeldCount = 0;
	// Brain health: conditions (bits of BrainCondition), seizures had, days of low mood running, neurons silenced
	// by injury, infection or dementia (bit per neuron, first 32), and alcohol in the blood (not saved) and tolerance.
	uint16_t Conditions = 0;
	uint16_t Seizures = 0, LowMoodDays = 0;
	uint32_t Lesions = 0;
	float Drink = 0.0f, Tolerance = 0.0f;
	std::array<float, kDrugs> Dose{}, Hooked{}; // Each drug in the body now (not saved), and tolerance built up.

	SkillSet Skills = 0; // What this NPC knows how to do.
	SkillEffects Own;

	// Who they are to others: a name in their band's speech, and the few people they know best,
	// with how much they trust each (-1 a cheat they won't help, +1 someone they'd trust with anything).
	uint16_t Name = 0;
	static constexpr int kBonds = 4;
	std::array<uint32_t, kBonds> BondWith{};
	std::array<float, kBonds> Trust{};
	float Reputation = 0.0f; // How much those who know them trust them, summed; worked out each step.
	bool Leads = false;      // Whether they led their band last step.
	// The best-watered place they have lived, remembered for droughts; taught to children.
	float RefugeLat = 0.0f;
	float RefugeLon = 0.0f;
	float RefugeWater = 0.0f; // How wet it was, fading slowly as the memory grows old.
	float Grief = 0.0f;       // Sorrow for someone they loved who died; it weighs on them and fades.
	uint8_t Kind = 0;         // 0 an NPC (early Homo sapiens); otherwise one of OtherKinds().
	float OtherShare = 0.0f;  // Share of their ancestry from the other kinds of human.
	float BabyFatherShare = 0.0f; // The same for the father of the child she carries.
	uint32_t Spouse = 0;      // Who they are married to; 0 for no one.
	uint16_t Line = 0;        // Their family line: the name of its founder, passed down from the father (or the mother if he is unknown); 0 for none yet.
	uint8_t Status = 1;       // Their place in society: 0 enslaved, 1 common, 2 middling (traders, learned), 3 among the rich and powerful.

	float TrustIn(uint32_t Other) const
	{
		for (int b = 0; b < kBonds; ++b)
		{
			if (BondWith[b] == Other) return Trust[b];
		}
		return 0.0f;
	}
	// Changes how much they trust someone, making room by forgetting whoever matters least.
	void Feel(uint32_t Other, float Delta)
	{
		int Slot = -1;
		for (int b = 0; b < kBonds && Slot < 0; ++b)
		{
			if (BondWith[b] == Other) Slot = b;
		}
		if (Slot < 0)
		{
			Slot = 0;
			for (int b = 1; b < kBonds; ++b)
			{
				if (std::abs(Trust[b]) < std::abs(Trust[Slot])) Slot = b;
			}
			if (BondWith[Slot] != 0 && std::abs(Trust[Slot]) >= std::abs(Delta)) return;
			BondWith[Slot] = Other;
			Trust[Slot] = 0.0f;
		}
		Trust[Slot] = std::clamp(Trust[Slot] + Delta, -1.0f, 1.0f);
	}    // What those skills do for this NPC's own gathering, hunting and carrying.

	void LearnSkill(int Skill)
	{
		Skills |= SkillSet(1) << Skill;
		Own = EffectsOf(Skills);
	}

	float Pleasure = 0.0f; // One-off good feelings today, such as company or a kill.
	float RewardBaseline = 0.0f;
	float Wellbeing = 0.0f; // Smoothed over recent days.
	int BandSize = 1;
	bool Alive = true;

	double AgeYears() const { return AgeDays / 365.0; }
	int BrainSize() const { return Genes ? Genes->Hidden() : kBrainHidden; }

	// Sizes what the NPC learns in its life to the brain it was born with.
	void FitBrain()
	{
		LearnedW2.assign(static_cast<size_t>(BrainSize()) * kBrainActions, 0.0f);
		LastHidden.assign(static_cast<size_t>(BrainSize()), 0.0f);
	}
	bool IsChild() const { return AgeYears() < 12.0; }

	template <class A>
	void Serialize(A& Ar)
	{
		Ar.Io(Id), Ar.Io(Mother), Ar.Io(Father), Ar.Io(Generation), Ar.Io(Female), Ar.Io(Lat), Ar.Io(Lon), Ar.Io(AgeDays), Ar.Io(Camp);
		Ar.Io(Energy), Ar.Io(Water), Ar.Io(Fatigue), Ar.Io(Health), Ar.Io(Fear), Ar.Io(Loneliness), Ar.Io(SocialNeed);
		Ar.Io(CarriedKg), Ar.Io(HuntSkill), Ar.Io(ForageSkill), Ar.Io(Heading), Ar.Io(OffsetLat), Ar.Io(OffsetLon);
		Ar.Io(PregnantDays), Ar.Io(LastBirthDay), Ar.Io(BabyFather), Ar.Io(BabyFatherGenes), Ar.Io(Children);
		Ar.Io(Genes), Ar.Io(LearnedW2), IoGrown(Ar, LearnedB2, kOldActions, false);
		if (Ar.IsReading() && Ar.Version < 59) WidenRows(LearnedW2, kOldActions, kBrainActions, false);
		IoGrown(Ar, LastInputs, kOldInputs, true), Ar.Io(LastHidden), IoGrown(Ar, LastChoice, kOldActions, false), Ar.Io(LastAction), IoGrown(Ar, ActionCounts, kOldActions, false);
		Ar.Io(Skills), Ar.Io(Pleasure), Ar.Io(RewardBaseline), Ar.Io(Wellbeing), Ar.Io(BandSize), Ar.Io(Alive);
		if (Ar.Version >= 4) Ar.Io(Name), Ar.Io(BondWith), Ar.Io(Trust), Ar.Io(Leads);
		if (Ar.Version >= 5) Ar.Io(RefugeLat), Ar.Io(RefugeLon), Ar.Io(RefugeWater);
		if (Ar.Version >= 6) Ar.Io(Grief);
		if (Ar.Version >= 8) Ar.Io(Kind), Ar.Io(OtherShare), Ar.Io(BabyFatherShare);
		if (Ar.Version >= 49) Ar.Io(Status);
		if (Ar.Version >= 51) Ar.Io(Line);
		if (Ar.Version >= 52) Ar.Io(Spouse);
		if (Ar.Version >= 53) Ar.Io(Dopamine), Ar.Io(Serotonin), Ar.Io(Cortisol), Ar.Io(Noradrenaline), Ar.Io(Oxytocin);
		if (Ar.Version >= 54) Ar.Io(Episodes);
		if (Ar.Version >= 55) Ar.Io(Conditions), Ar.Io(Seizures), Ar.Io(LowMoodDays), Ar.Io(Lesions), Ar.Io(Tolerance);
		if (Ar.Version >= 57) Ar.Io(Hooked);
		if (Ar.IsReading()) Own = EffectsOf(Skills);
	}
};

inline constexpr int kWords = 16;

// What each word slot stands for. The sounds are the people's own; the meanings are fixed.
inline const char* WordMeaning(int Slot)
{
	static const char* Meanings[kWords] = {"water", "food", "danger", "lion", "fire", "mother", "child", "come",
		"go", "hunt", "meat", "plant", "sun", "night", "friend", "no"};
	return (Slot >= 0 && Slot < kWords) ? Meanings[Slot] : "?";
}

// Turns a word's number into something sayable: one to three syllables.
inline std::string SayWord(uint16_t Word)
{
	static const char* Starts[] = {"", "b", "d", "g", "h", "k", "l", "m", "n", "p", "r", "s", "t", "w", "y", "z"};
	static const char* Vowels[] = {"a", "e", "i", "o", "u", "aa", "ee", "oo"};
	std::string Out;
	const int Syllables = 1 + Word % 3;
	uint32_t Bits = Word / 3u;
	for (int i = 0; i < Syllables; ++i)
	{
		Out += Starts[Bits % 16u];
		Bits /= 16u;
		Out += Vowels[(Bits + static_cast<uint32_t>(i) * 3u) % 8u];
		Bits /= 4u;
	}
	return Out;
}

struct Camp
{
	int Id = 0;
	double Lat = 0.0;
	double Lon = 0.0;
	std::vector<int> Members; // Indices into the NPC list, rebuilt daily.
	// The best place the camp's scouts have reported, and how good it looked.
	double ScoutLat = 0.0;
	double ScoutLon = 0.0;
	double ScoutScore = -1.0;
	int DaysHere = 0;
	// What anyone at camp can see today, read once per camp instead of once per person.
	float SeenDanger = 0.0f;
	float SeenFood = 0.0f;
	float SeenGame = 0.0f;
	float SeenWater = 0.0f;
	float SeenSeason = 0.0f;
	float SeenStrangers = 0.0f;  // Other bands within a day or two's walk, 0..1; not saved.
	float LeaderStanding = 0.0f; // How well thought of the band's leader is, 0..1 (0 with no leader); not saved.
	// Share of grown-ups' time spent teaching, trading and fighting this step; not saved.
	float Teachers = 0.0f, Traders = 0.0f, Fighters = 0.0f;
	// Share of what the land around the camp can feed that is still free (0 = full).
	float Room = 1.0f;
	// What anyone in camp knows, and what that does for everyone there.
	SkillSet Known = 0;
	SkillEffects Effects;
	// What camps within a few days' walk know: people pick that up too, more slowly, but only
	// from camps whose speech they can follow.
	SkillSet Nearby = 0;
	// The band's calls and words: each slot drifts to a new random word now and then, and bands that
	// meet borrow words from each other. Bands sharing fewer than half can't understand each other.
	std::array<uint16_t, kWords> Words{};
	float Store = 0.0f; // Kg of dried and smoked food put by for lean times.
	uint8_t Kind = 0;   // The kind of human the band started as.
	uint16_t Crops = 0; // What the band sows (bits of AllCrops()).
	int Neighbour = 0; // Id of a camp within reach this step, 0 if none.
	// For Step(): the wettest place within reach, and the squares the band gathers in and how
	// much food they hold on average.
	float BestWater = 0.0f;
	std::array<int64_t, 5> ForageSquares{};
	float ForageKg = 0.0f;
	// Materials the band has come across, what it has made from them, and its words for both,
	// kept sorted by what they name (see People::MaterialKey and InventionKey).
	uint64_t Met = 0;
	std::vector<uint32_t> Inventions;
	std::vector<std::pair<uint32_t, uint16_t>> Lexicon;
	// What the band believes (ids into People's list of beliefs), at most three.
	std::vector<uint32_t> Faith;
	float Cohesion = 0.0f; // From its beliefs' practices, worked out each step.
	int DeathsLately = 0;  // Deaths since the band last wondered why.
	uint32_t Leader = 0;   // The most trusted adult, worked out each step.
	uint32_t State = 0;    // The chiefdom, kingdom or other state it belongs to (see Polities.h), 0 none.
	uint32_t TalliedState = UINT32_MAX; // State at the last tally, so its schools can move with it; not saved.
	uint16_t Sick = 0;     // The sickness going through the band now (see Diseases.h), 0 none.
	int SickDays = 0;
	std::vector<std::pair<uint16_t, float>> Exposed; // Sicknesses the band's people have lived through, and the last year.

	// What the camp sees, knows and who belongs to it are worked out again each step, so only the
	// rest is saved.
	template <class A>
	void Serialize(A& Ar)
	{
		Ar.Io(Id), Ar.Io(Lat), Ar.Io(Lon), Ar.Io(ScoutLat), Ar.Io(ScoutLon), Ar.Io(ScoutScore), Ar.Io(DaysHere), Ar.Io(Room), Ar.Io(Words);
		if (Ar.Version >= 2) Ar.Io(Met), Ar.Io(Inventions), Ar.Io(Lexicon);
		if (Ar.Version >= 3) Ar.Io(Faith), Ar.Io(DeathsLately);
		if (Ar.Version >= 7) Ar.Io(Store);
		if (Ar.Version >= 8) Ar.Io(Kind);
		if (Ar.Version >= 9) Ar.Io(Crops);
		if (Ar.Version >= 4) Ar.Io(Leader);
		if (Ar.Version >= 14) Ar.Io(State);
		if (Ar.Version >= 15) Ar.Io(Sick), Ar.Io(SickDays), Ar.Io(Exposed);
	}
};

// Someone who made a difference: found a skill, was born with a record brain or first reached
// new land. Their family and life are kept so their story can be told.
struct Notable
{
	uint32_t Id = 0;
	uint32_t Mother = 0;
	uint32_t Father = 0;
	bool Female = false;
	int Generation = 0;
	int Brain = 0;
	double BornYear = 0.0;
	std::string Speech; // Their band's word for water when they were noted.
	uint16_t Name = 0;
	std::vector<std::string> Deeds;
	std::vector<uint32_t> Partners;
	std::vector<uint32_t> Children;
	bool Dead = false;
	std::string Death;
	double LastLat = 0.0;
	double LastLon = 0.0;
	uint8_t Kind = 0;

	template <class A>
	void Serialize(A& Ar)
	{
		Ar.Io(Id), Ar.Io(Mother), Ar.Io(Father), Ar.Io(Female), Ar.Io(Generation), Ar.Io(Brain), Ar.Io(BornYear), Ar.Io(Speech);
		Ar.Io(Deeds), Ar.Io(Partners), Ar.Io(Children), Ar.Io(Dead), Ar.Io(Death), Ar.Io(LastLat), Ar.Io(LastLon);
		if (Ar.Version >= 4) Ar.Io(Name);
		if (Ar.Version >= 8) Ar.Io(Kind);
	}
};

// The first time something was made, and how often bands hit on it again by themselves.
struct InventionRecord
{
	uint32_t Id = 0;
	double Year = 0.0;
	uint32_t Inventor = 0;
	int CampId = 0;
	double Lat = 0.0;
	double Lon = 0.0;
	uint16_t Word = 0; // What its makers called it.
	int Times = 0;     // Bands that made it by themselves, without learning it.
	// How it came about: 0 by people trying things. Kept so ideas from other sources can be told apart later.
	int Origin = 0;

	template <class A>
	void Serialize(A& Ar)
	{
		Ar.Io(Id), Ar.Io(Year), Ar.Io(Inventor), Ar.Io(CampId), Ar.Io(Lat), Ar.Io(Lon), Ar.Io(Word), Ar.Io(Times), Ar.Io(Origin);
	}
};

// A belief as it was first taught, and how far it has spread.
struct BeliefRecord
{
	uint32_t Id = 0;
	int Subject = 0;
	int Claim = 0;
	int Practice = 0;
	uint32_t Parent = 0; // The belief it split from, 0 if none.
	double Year = 0.0;
	uint32_t Founder = 0;
	int CampId = 0;
	double Lat = 0.0;
	double Lon = 0.0;
	uint16_t Word = 0; // What its first believers called it.
	int Peak = 0;      // Most bands that ever held it at once.
	int NextMark = 50; // Bands it must reach for the next event (the first makes it a religion).
	int Origin = 0;    // 0: from people wondering, as with inventions.

	template <class A>
	void Serialize(A& Ar)
	{
		Ar.Io(Id), Ar.Io(Subject), Ar.Io(Claim), Ar.Io(Practice), Ar.Io(Parent), Ar.Io(Year), Ar.Io(Founder), Ar.Io(CampId), Ar.Io(Lat), Ar.Io(Lon);
		Ar.Io(Word), Ar.Io(Peak), Ar.Io(NextMark), Ar.Io(Origin);
		if (Ar.IsReading() && Ar.Version < 11 && Subject >= kOldSubjectCount) Subject += SubjectCount() - kOldSubjectCount;
	}
};

struct PeopleSettings
{
	// Omo Kibish in southern Ethiopia, among the oldest Homo sapiens sites in East Africa.
	double StartLat = 5.4;
	double StartLon = 35.9;
	int StartCount = 30;
	// Optional hard limit on the number of people; 0 means none. Normally the land sets the limit.
	int MaxPeople = 0;
	// How many people a square km of the greenest land can feed. The real figure for hunter-gatherers
	// is about 0.05-0.1; this is much lower so the whole world's people stay affordable to simulate.
	double PeoplePerKm2 = 0.0003;
	// A camp this big starts to think about splitting.
	int SplitSize = 40;
	// Food people can gather from plants (fruit, nuts, roots) in a quarter-degree square at full plant cover.
	double GatherableKg = 3000.0;
	// If everyone dies, a new band arrives at the start, born with the instincts of the most
	// successful NPCs so far (lightly mutated), so the run goes on and keeps what evolved.
	bool NewBandWhenGone = true;
	// Neanderthals, Denisovans and the other kinds of human alive at the start, in their real homes.
	// shortcut: off by default until tuned; in tests Neanderthals die out within centuries and
	// Homo naledi spreads across Africa, neither like the real record.
	bool OtherHumans = false;
	// How fast people hit on skills, compared with real history: at 1, a world of about 3,000
	// people who know what a skill builds on takes about as long to find it as people really did
	// (Skill::YearsToFind). More people find things sooner, fewer later; the clever and curious
	// are likelier to be the ones who do.
	double DiscoveryPace = 1.0;
	// Tries a year at making something new from materials, per person of average wits and curiosity.
	double InventionTriesPerYear = 2e-4;
	// Chance a year that one person of average wits, in a band that can talk, explains something
	// with a new belief; hardship makes it up to four times likelier.
	double BeliefTriesPerYear = 1e-5; // Run 4 had 50 religions 3,000 years after the first belief at 5e-5.
	// CPU threads for Step(); 0 uses all cores. Results are the same for any number.
	int Threads = 0;
};

class People
{
public:
	People(Ecosystem* InEco, uint64_t Seed, const PeopleSettings& InSettings = PeopleSettings())
		: Eco(InEco), Dice(Seed ^ 0x5eed0fa11ull), BaseSeed(Seed), Settings(InSettings)
	{
		Regions.assign(6, false);
		Regions[0] = true; // Africa
		StartBand();
		PlaceNames[0] = LandName(Camps[0], 0);
		AddEvent("A band of " + std::to_string(Settings.StartCount) + " people wakes up in East Africa, knowing nothing. They call their land " + PlaceNames[0]);
	}

	// ---- Queries ----------------------------------------------------------------------------

	// Which land a place is in: 0 Africa, 1 Asia, 2 Europe, 3 Australia, 4 the Americas, 5 elsewhere.
	static int RegionOf(double Lat, double Lon)
	{
		if (Lon < -30.0) return Lon > -169.0 ? 4 : 1; // West of the Bering Strait is Siberia, in Asia.
		if (Lat < -10.0 && Lon > 112.0) return 3;
		if (Lat < 37.5 && Lon > -20.0 && Lon < 52.0)
		{
			if (Lat < 12.0) return 0;
			// Southern Europe's shores reach below Africa's northern tip: Spain, Sicily and Malta, Greece and Crete.
			if ((Lon > -10.0 && Lon < -1.5 && Lat > 36.0) || (Lon >= 12.0 && Lon < 16.0 && Lat > 35.7) ||
				(Lon >= 19.0 && Lon < 27.0 && Lat > 34.7))
				return 2;
			if (Lat >= 31.7 && Lon >= 26.0) return 1; // Anatolia, Cyprus and the Levant: Africa's shore is all south of here.
			// The Red Sea and Sinai separate Africa from Arabia and the Levant.
			const double Edge = Lat < 29.0 ? 43.0 - (Lat - 13.0) * 9.0 / 16.0 : 32.5;
			return Lon < Edge ? 0 : 1;
		}
		if (Lat >= 36.0 && Lon > -12.0 && Lon < 40.0 && !(Lat < 42.0 && Lon > 26.0)) return 2;
		if (Lon >= 26.0) return 1;
		return 5;
	}

	const std::vector<Npc>& All() const { return Npcs; }
	const std::vector<Camp>& AllCamps() const { return Camps; }
	const std::vector<Polity>& AllStates() const { return States; }
	// Conquerors take over the city and colleges they capture and run them (Goths in Rome, Mongols in China).
	static void TakeOver(Polity& Win, Polity& Lose)
	{
		if (!Win.City && Lose.City) Win.City = Lose.City;
		Win.Universities = static_cast<uint16_t>(std::min(65535, Win.Universities + Lose.Universities));
		Win.Libraries = static_cast<uint16_t>(std::min(65535, Win.Libraries + Lose.Libraries));
		Lose.Universities = Lose.Libraries = 0;
	}
	const std::vector<Disease>& AllDiseases() const { return Diseases; }
	long long DiseaseDeathsSoFar() const { return DiseaseDeaths; }
	// Bands sick right now.
	int SickBands() const { return static_cast<int>(std::count_if(Camps.begin(), Camps.end(), [](const Camp& C) { return C.Sick != 0; })); }
	// Starts a sickness in a band, as if it had just jumped to people there; returns its id.
	uint16_t StartDisease(size_t Slot, int Source, float Deadliness, float Spread, int Days)
	{
		Camp& C = Camps[Slot];
		Disease D;
		D.Id = static_cast<uint16_t>(Diseases.size() + 1);
		D.Word = static_cast<uint16_t>(C.Words[1] * 613u + C.Words[9] * 7u + D.Id * 4099u);
		D.Source = Source, D.Deadliness = Deadliness, D.Spread = Spread, D.Days = Days;
		D.Year = Eco->Years(), D.CampId = C.Id, D.Lat = C.Lat, D.Lon = C.Lon;
		Diseases.push_back(D);
		C.Sick = D.Id, C.SickDays = 0;
		Diseases.back().Bands = 1;
		return D.Id;
	}
	std::string DiseaseName(const Disease& D) const
	{
		return "\"" + SayWord(D.Word) + "\" (" + (D.Source >= 0 ? "caught from " + std::string(Eco->GetSpecies()[static_cast<size_t>(D.Source)].Name) : std::string("a sickness of crowds")) + ")";
	}
	// Every sickness that has killed anyone, deadliest first.
	std::string DiseasesText() const
	{
		std::vector<const Disease*> L;
		for (const Disease& D : Diseases) L.push_back(&D);
		std::sort(L.begin(), L.end(), [](const Disease* A, const Disease* B) { return A->Killed != B->Killed ? A->Killed > B->Killed : A->Id < B->Id; });
		std::string Out = std::to_string(Diseases.size()) + " sicknesses have arisen; " + std::to_string(DiseaseDeaths) + " people have died of them; " +
			std::to_string(SickBands()) + " bands are sick now\n\n";
		char Buf[200];
		for (const Disease* D : L)
		{
			int Now = 0;
			for (const Camp& C : Camps) Now += C.Sick == D->Id;
			std::snprintf(Buf, sizeof(Buf), ": first in year %.0f near %.1f, %.1f; kills %.0f%% of those who never met it; %lld dead in %lld bands; %d great plagues; %s\n",
				D->Year, D->Lat, D->Lon, D->Deadliness * 100.0, D->Killed, D->Bands, D->Waves, Now ? ("in " + std::to_string(Now) + " bands now").c_str() : "gone for now");
			Out += DiseaseName(*D) + Buf;
		}
		return Out;
	}
	int PolityCount() const { return static_cast<int>(States.size()); }
	int TradeRoutes() const
	{
		size_t N = 0;
		for (const Polity& S : States) N += S.Partners.size();
		return static_cast<int>(N / 2);
	}
	double WorldTradePerYear() const { return WorldTrade; }
	// Farmed squares and how worn their soil is on average (0 .. 0.5), and forest cleared for fields in km2.
	int FarmedSquares() const { return static_cast<int>(Worn.size()); }
	double AverageWear() const
	{
		double T = 0.0;
		for (const auto& [Key, W] : Worn) T += W;
		return Worn.empty() ? 0.0 : T / static_cast<double>(Worn.size());
	}
	double ForestClearedKm2() const { return ForestCleared * 750.0; } // shortcut: a quarter-degree square is about 750 km2 at mid latitudes.
	// Sends settlers from a state across the sea, up to Range km; true if they landed.
	bool SendVoyage(uint32_t StateId, double Range)
	{
		Polity* S = StateById(StateId);
		return S && Voyage(*S, Range);
	}
	// What the minds have written, and all of it as one text, oldest first.
	const std::vector<Writing>& Writings() const { return Library; }
	std::string LibraryText() const
	{
		std::string Out = std::to_string(Library.size()) + " writings\n\n";
		char Buf[40];
		for (const Writing& W : Library)
		{
			std::snprintf(Buf, sizeof(Buf), "Year %.0f: ", W.Year);
			Out += Buf + W.Kind + " by " + W.Author + ", of " + W.Place + "\n  " + W.Text + "\n\n";
		}
		return Out;
	}
	// Craft guilds in a state's towns: from money and writing until factories take their work.
	static int Guilds(const Polity& S)
	{
		static const int Money = SkillNamed("money"), Writing = SkillNamed("writing"), Factories = SkillNamed("factories");
		return Has(S.Known, Money) && Has(S.Known, Writing) && !Has(S.Known, Factories) ? S.Towns : 0;
	}
	// How unequal the world is: the Gini index of food put by per head across all bands, 0 equal .. 1.
	double WorldGini() const
	{
		std::vector<double> V;
		for (const Camp& C : Camps)
			if (!C.Members.empty()) V.push_back(C.Store / static_cast<double>(C.Members.size()));
		if (V.size() < 2) return 0.0;
		std::sort(V.begin(), V.end());
		double Sum = 0.0, Weighted = 0.0;
		for (size_t i = 0; i < V.size(); ++i) Sum += V[i], Weighted += (2.0 * static_cast<double>(i + 1) - static_cast<double>(V.size()) - 1.0) * V[i];
		return Sum > 0.0 ? Weighted / (static_cast<double>(V.size()) * Sum) : 0.0;
	}
	// How many people on the real Earth each person here stands for, by how their band feeds itself:
	// the sim's land holds about a three-hundredth of the real foragers' density, and each way of
	// farming more. Calibrated so a world that knows it all holds about 8 billion.
	// How many real people each sim person stands for: what feeds them, scaled by how long they
	// live (LifeYears 0 means not yet counted). Long lives and modern farming give today's 8 billion;
	// short lives on old farms give the few hundred million of the farming ages.
	static double RealPerPerson(SkillSet Known, double LifeYears = 0.0)
	{
		static const int Farming = SkillNamed("farming"), Irrigation = SkillNamed("irrigation"), Iron = SkillNamed("iron"), Steam = SkillNamed("steam engines"),
			Fertilizers = SkillNamed("fertilizers");
		const double K = Has(Known, Fertilizers) ? 12000.0 : Has(Known, Steam) ? 5000.0 : Has(Known, Iron) ? 3000.0 : Has(Known, Irrigation) ? 2000.0 : Has(Known, Farming) ? 1000.0 : 100.0;
		return K * (LifeYears > 0.0 ? std::clamp(LifeYears / 45.0, 0.5, 1.6) : 1.0);
	}
	// Skills from the steam engine on, and from the last century or so: a state can use them only
	// with cities and readers, and the newest only with universities too. Bands outside states can't.
	static SkillSet IndustrialSkills()
	{
		static const SkillSet Mask = [] { SkillSet M = 0; for (size_t k = 0; k < AllSkills().size(); ++k) if (AllSkills()[k].YearsAgo <= 300.0) M |= SkillSet(1) << k; return M; }();
		return Mask;
	}
	static SkillSet ModernSkills()
	{
		static const SkillSet Mask = [] { SkillSet M = 0; for (size_t k = 0; k < AllSkills().size(); ++k) if (AllSkills()[k].YearsAgo <= 130.0) M |= SkillSet(1) << k; return M; }();
		return Mask;
	}
	// The world's people on the real Earth's scale.
	double RealPopulation() const
	{
		double N = 0.0;
		for (const Polity& S : States) N += S.RealPeople;
		for (const Camp& C : Camps)
			if (!C.State) N += static_cast<double>(C.Members.size()) * RealPerPerson(C.Known & ~IndustrialSkills(), LifeExpectancy);
		return N;
	}
	// Families of languages: tongues that still share a few words (cognates) with each other.
	int LanguageFamilies() const
	{
		std::vector<const Camp*> Firsts;
		for (const Camp* L : LanguageCamps())
		{
			bool Related = false;
			for (const Camp* F : Firsts)
			{
				int Shared = 0;
				for (int w = 0; w < kWords; ++w) Shared += L->Words[static_cast<size_t>(w)] == F->Words[static_cast<size_t>(w)];
				if (L->Kind == F->Kind && Shared >= 3) Related = true;
				if (Related) break;
			}
			if (!Related) Firsts.push_back(L);
		}
		return static_cast<int>(Firsts.size());
	}
	// Scripts in use by states.
	int ScriptsInUse() const
	{
		std::vector<uint16_t> Used;
		for (const Polity& S : States)
			if (S.Script) Used.push_back(S.Script);
		std::sort(Used.begin(), Used.end());
		return static_cast<int>(std::unique(Used.begin(), Used.end()) - Used.begin());
	}
	// How well the world's people in states live on average, 0 .. 1.
	double WorldWelfare() const
	{
		double W = 0.0, N = 0.0;
		for (const Polity& S : States) W += S.Welfare * S.Members, N += S.Members;
		return N > 0.0 ? W / N : 0.0;
	}
	int WorldWarsSoFar() const { return WorldWars; }
	int NuclearStates() const { return static_cast<int>(std::count_if(States.begin(), States.end(), [](const Polity& S) { return Nuclear(S); })); }
	int RumoursSoFar() const { return Rumours; }
	// Living kingdoms, empires and nations: each a culture with its own customs.
	int Cultures() const { return static_cast<int>(std::count_if(States.begin(), States.end(), [](const Polity& S) { return S.Bands > 0 && S.Tier >= Kingdom; })); }
	int RelicsIn(uint8_t State) const { return static_cast<int>(std::count_if(Relics.begin(), Relics.end(), [State](const Relic& R) { return R.State == State; })); }
	const std::vector<Relic>& AllRelics() const { return Relics; }
	const std::vector<HistoryEntry>& AllHistory() const { return History; }
	// The key points of history: each thousand years, its 10 weightiest moments in order.
	std::vector<std::vector<const HistoryEntry*>> HistoryEras() const
	{
		std::map<long long, std::vector<const HistoryEntry*>> Eras;
		for (const HistoryEntry& H : History) Eras[static_cast<long long>(std::floor(H.Year / 1000.0))].push_back(&H);
		std::vector<std::vector<const HistoryEntry*>> Out;
		for (auto& [Era, List] : Eras)
		{
			std::stable_sort(List.begin(), List.end(), [](const HistoryEntry* A, const HistoryEntry* B) { return A->Weight > B->Weight; });
			if (List.size() > 10) List.resize(10);
			std::stable_sort(List.begin(), List.end(), [](const HistoryEntry* A, const HistoryEntry* B) { return A->Year < B->Year; });
			Out.push_back(List);
		}
		return Out;
	}
	std::string HistoryText() const
	{
		std::string Out = "THE BOOK OF THE WORLD\nOnly the key moments: at most ten for each thousand years.\n";
		for (const auto& Era : HistoryEras())
		{
			const long long From = static_cast<long long>(std::floor(Era.front()->Year / 1000.0)) * 1000;
			Out += "\n== Years " + std::to_string(From) + " to " + std::to_string(From + 999) + " (" + AgoText(static_cast<double>(From)) + ") ==\n";
			for (const HistoryEntry* H : Era) Out += "Year " + std::to_string(static_cast<long long>(H->Year)) + ": " + H->Text + ".\n";
		}
		return Out;
	}
	std::string ChronicleJson() const
	{
		std::string Out = "{\"eras\": [";
		bool FirstEra = true;
		for (const auto& Era : HistoryEras())
		{
			const long long From = static_cast<long long>(std::floor(Era.front()->Year / 1000.0)) * 1000;
			Out += std::string(FirstEra ? "" : ",") + "\n  {\"from_year\": " + std::to_string(From) + ", \"to_year\": " + std::to_string(From + 999) + ", \"when\": \"" +
				minds::JsonEscape(AgoText(static_cast<double>(From))) + "\", \"entries\": [";
			FirstEra = false;
			for (size_t i = 0; i < Era.size(); ++i)
				Out += std::string(i ? "," : "") + "\n    {\"year\": " + std::to_string(static_cast<long long>(Era[i]->Year)) + ", \"when\": \"" + minds::JsonEscape(AgoText(Era[i]->Year)) +
					"\", \"type\": \"" + HistoryTypeName(Era[i]->Kind) + "\", \"importance\": " + std::to_string(Era[i]->Weight) + ", \"text\": \"" + minds::JsonEscape(Era[i]->Text) + ".\"}";
			Out += "]}";
		}
		return Out + "\n]}\n";
	}
	std::string ArtifactsJson() const
	{
		static const char* Status[] = {"buried", "found", "destroyed"};
		static const char* Facts[] = {"who may rule", "the dead", "strangers", "its gods", "a law"};
		std::string Out = "{\"artifacts\": [";
		for (size_t i = 0; i < Relics.size(); ++i)
		{
			const Relic& R = Relics[i];
			char Where[64];
			std::snprintf(Where, sizeof(Where), "%.2f, %.2f", R.Lat, R.Lon);
			Out += std::string(i ? "," : "") + "\n  {\"what\": \"" + RelicName(R.Kind) + "\", \"culture\": \"" + minds::JsonEscape(R.Culture) + "\", \"year_made\": " +
				std::to_string(static_cast<long long>(R.Made)) + ", \"when_made\": \"" + minds::JsonEscape(AgoText(R.Made)) + "\", \"about\": \"" + Facts[R.FactKind % 5] +
				"\", \"fact\": \"" + minds::JsonEscape(R.Fact) + "\", \"lat_lon\": \"" + Where + "\", \"in\": \"" + LandOf(R.Lat, R.Lon) + "\", \"status\": \"" + Status[R.State % 3] + "\"";
			if (R.State != Relic::Buried) Out += ", \"year_" + std::string(R.State == Relic::Found ? "found" : "lost") + "\": " + std::to_string(static_cast<long long>(R.When));
			if (!R.By.empty()) Out += ", \"found_by\": \"" + minds::JsonEscape(R.By) + "\", \"read_as\": \"" + minds::JsonEscape(R.Reading) + "\", \"misread\": " + (R.Misread ? "true" : "false");
			if (R.State == Relic::Destroyed)
				Out += ", \"how_lost\": \"" + minds::JsonEscape(R.Cause) + "\", \"ever_seen\": " + (R.Seen ? "true" : "false") + ", \"last_proof\": " + (R.LastProof ? "true" : "false") +
					", \"never_know\": \"" + minds::JsonEscape(NeverKnow(R)) + "\"";
			Out += "}";
		}
		return Out + "\n]}\n";
	}
	// Every relic lost forever, oldest loss first: what the world will never know.
	std::string LostForeverText() const
	{
		std::string Out = "LOST FOREVER\nEverything the cultures of the world left behind that is now gone for good.\n";
		for (const Relic& R : Relics)
		{
			if (R.State != Relic::Destroyed) continue;
			std::string What = RelicName(R.Kind);
			What[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(What[0])));
			Out += "\n" + What + " of " + R.Culture + ", made in year " + std::to_string(static_cast<long long>(R.Made)) + " (" + AgoText(R.Made) + ") in " + LandOf(R.Lat, R.Lon) + ".\n";
			Out += "  It showed: " + R.Fact + ".\n";
			Out += "  Lost in year " + std::to_string(static_cast<long long>(R.When)) + ": " + R.Cause + ". " +
				(R.Seen ? "Before that, " + R.By + " saw it" + (R.Misread ? " and misread it." : ".") : std::string("No one ever saw it.")) + "\n";
			Out += "  " + NeverKnow(R) + "\n";
		}
		return Out;
	}
	int MusicBands() const { return static_cast<int>(std::count_if(Camps.begin(), Camps.end(), [](const Camp& C) { return !C.Members.empty() && Music(C); })); }
	int MoralGodStates() const { return static_cast<int>(std::count_if(States.begin(), States.end(), [](const Polity& S) { return S.Bands > 0 && MoralGods(S); })); }
	int DebunkedSoFar() const { return Debunked; }
	int FreePressStates() const { return static_cast<int>(std::count_if(States.begin(), States.end(), [](const Polity& S) { return S.Bands > 0 && Medium(S) >= 2 && FreePress(S); })); }
	int WellBands() const { return static_cast<int>(std::count_if(Camps.begin(), Camps.end(), [](const Camp& C) { return !C.Members.empty() && Wells(C); })); }
	int AqueductStates() const { return static_cast<int>(std::count_if(States.begin(), States.end(), [](const Polity& S) { return Aqueducts(S); })); }
	int SanitationStates() const { return static_cast<int>(std::count_if(States.begin(), States.end(), [](const Polity& S) { return Sanitation(S); })); }
	int ThinkerSchools() const { return static_cast<int>(std::count_if(States.begin(), States.end(), [](const Polity& S) { return S.Discoveries >= 3; })); }
	// Everyone killed by quakes, tsunamis, storms, floods and droughts; and how many of each there have been.
	long long DisasterDeaths() const { return DisasterDead; }
	const std::array<int, 5>& DisasterCounts() const { return Struck; }
	int SlaveStates() const { return static_cast<int>(std::count_if(States.begin(), States.end(), [](const Polity& S) { return S.Slavery; })); }
	int RevolutionsSoFar() const
	{
		int N = 0;
		for (const Polity& S : States) N += S.Revolutions;
		return N;
	}
	// How many states are ruled each way (see GovName).
	int StatesRuledBy(int Gov) const
	{
		return static_cast<int>(std::count_if(States.begin(), States.end(), [Gov](const Polity& S) { return S.Gov == Gov; }));
	}
	int MonumentsBuilt() const
	{
		int N = 0;
		for (const Polity& S : States) N += S.Monuments;
		return N;
	}
	// Bands settled across the open sea so far.
	int ColoniesFounded() const { return Colonies; }
	// Over the last year: mean age at death, and births and deaths for every thousand alive.
	double LifeExpectancyYears() const { return LifeExpectancy; }
	double BirthsPer1000() const { return BirthRate; }
	double DeathsPer1000() const { return DeathRate; }
	// Share of the world's people who can read, and its universities.
	double WorldLiteracy() const
	{
		double R = 0.0;
		for (const Polity& S : States) R += S.Literacy * S.Members;
		return R / std::max(1, Alive());
	}
	int WorldUniversities() const
	{
		int N = 0;
		for (const Polity& S : States) N += S.Universities;
		return N;
	}
	// Gt of CO2 burned last year.
	double FuelPerYear() const { return FuelThisYear; }
	// Everyone killed in war and driven from home by it, and the latest battles, newest first.
	long long WarDeaths() const { return WarDead; }
	long long WarRefugees() const { return Refugees; }
	const std::vector<Battle>& AllBattles() const { return Battles; }
	std::string BattlesText(size_t Most = 300) const
	{
		std::string Out = std::to_string(WarDead) + " killed in war and " + std::to_string(Refugees) + " driven from home so far\n\n";
		char Buf[120];
		for (size_t k = Battles.size(); k-- > 0 && Battles.size() - k <= Most;)
		{
			const Battle& B = Battles[k];
			std::snprintf(Buf, sizeof(Buf), "Year %.0f, %s of %s (%.1f, %.1f): ", B.Year, B.Siege ? "siege" : "battle", PersonName(B.Place).c_str(), B.Lat, B.Lon);
			Out += Buf + B.Winner + " beats " + B.Loser + "; " + std::to_string(B.WinnerDead) + " and " + std::to_string(B.LoserDead) + " killed" +
				(B.Refugees ? ", " + std::to_string(B.Refugees) + " flee" : std::string()) + "\n";
		}
		return Out;
	}
	// People living in cities, in the whole world and in its biggest city.
	long long CityPeopleTotal() const
	{
		long long N = 0;
		for (const Polity& S : States) N += S.CityPeople;
		return N;
	}
	int BiggestCity() const
	{
		int N = 0;
		for (const Polity& S : States) N = std::max(N, S.CapitalPeople);
		return N;
	}
	// The cities of the world, biggest first.
	std::string CitiesText() const
	{
		std::vector<const Polity*> List;
		for (const Polity& S : States)
			if (S.City) List.push_back(&S);
		std::sort(List.begin(), List.end(), [](const Polity* A, const Polity* B) { return A->CapitalPeople != B->CapitalPeople ? A->CapitalPeople > B->CapitalPeople : A->Id < B->Id; });
		long long Urban = CityPeopleTotal();
		std::string Out = std::to_string(Urban) + " people live in cities, " + std::to_string(static_cast<int>(100.0 * static_cast<double>(Urban) / std::max(1, Alive()))) +
			"% of the world\n\n";
		char Buf[200];
		for (const Polity* S : List)
		{
			const double Scale = S->Members ? S->RealPeople / S->Members : 0.0;
			std::snprintf(Buf, sizeof(Buf), " (%.1f, %.1f): %d people (about %.0f real); %d cities in the state, %d people in them (%d%% of its people)\n", S->Lat, S->Lon, S->CapitalPeople,
				S->CapitalPeople * Scale, S->Towns, S->CityPeople, static_cast<int>(100.0 * S->CityPeople / std::max(1, S->Members)));
			Out += PersonName(S->City) + ", capital of " + StateName(*S) + Buf;
		}
		return Out;
	}
	const Polity* StateById(uint32_t Id) const
	{
		auto It = std::lower_bound(States.begin(), States.end(), Id, [](const Polity& S, uint32_t V) { return S.Id < V; });
		return It != States.end() && It->Id == Id ? &*It : nullptr;
	}
	Polity* StateById(uint32_t Id) { return const_cast<Polity*>(static_cast<const People*>(this)->StateById(Id)); }
	static std::string StateName(const Polity& S)
	{
		const std::string W = PersonName(S.Word);
		switch (S.Tier)
		{
		case Kingdom: return "the kingdom of " + W;
		case Empire: return "the " + W + " empire";
		case Nation: return "the nation of " + W;
		default: return "the " + W + " chiefdom";
		}
	}
	// The living states, biggest first: size, capital, ruler, religion, wars and laws.
	// What a person does for a living, read from their age, band and state: not stored, but the same
	// each time for the same person. Jobs open up as the state learns what they need.
	enum Job : uint8_t { JobChild, JobPupil, JobGatherer, JobHunter, JobFarmer, JobHerder, JobCraftsman, JobSoldier, JobPriest, JobMerchant, JobScribe, JobTeacher,
		JobDoctor, JobMiner, JobFactoryWorker, JobEngineer, JobScientist, JobProgrammer, JobElder, JobStudent, JobRetired, JobCount };
	static const char* JobName(int J)
	{
		static const char* Names[JobCount] = {"child", "pupil", "gatherer", "hunter", "farmer", "herder", "craftsman", "soldier", "priest", "merchant",
			"scribe", "teacher", "doctor", "miner", "factory worker", "engineer", "scientist", "programmer", "elder", "student", "retired"};
		return J < JobCount ? Names[J] : "";
	}
	// A fixed draw in [0, 1) for one person and one question.
	static double PersonDraw(uint32_t Id, uint64_t Salt)
	{
		uint64_t Z = (static_cast<uint64_t>(Id) * 0x9E3779B97F4A7C15ull) ^ (Salt * 0xBF58476D1CE4E5B9ull);
		Z = (Z ^ (Z >> 30)) * 0xBF58476D1CE4E5B9ull, Z = (Z ^ (Z >> 27)) * 0x94D049BB133111EBull, Z ^= Z >> 31;
		return static_cast<double>(Z >> 11) / 9007199254740992.0;
	}
	int JobOf(const Npc& P) const
	{
		const double Age = P.AgeYears();
		const Camp* C = Camps.empty() ? nullptr : &Camps[CampSlot(P.Camp)];
		const Polity* S = C && C->State ? StateById(C->State) : nullptr;
		// The course of a life: play, then school (longer where the law sends every child), perhaps university, work, and old age.
		if (Age < 6.0) return JobChild;
		if (Age < (S && S->Compulsory ? 16.0 : 12.0)) return S && S->Schools && (S->Compulsory || PersonDraw(P.Id, 1) < S->Literacy / 0.95) ? JobPupil : JobChild;
		if (Age >= 18.0 && Age < 23.0 && S && S->Universities && PersonDraw(P.Id, 8) < 0.3 * S->Literacy) return JobStudent;
		if (Age >= 65.0)
		{
			if (!S || !Has(S->Known, SkillNamed("factories"))) return JobElder;
			if (S->Welfare > 0.5f) return JobRetired; // A rich industrial state pays the old a pension; elsewhere they work on.
		}
		if (!S) return P.HuntSkill > P.ForageSkill ? JobHunter : JobGatherer;
		if (P.Status == 0) return Has(S->Known, SkillNamed("steam engines")) && PersonDraw(P.Id, 4) < 0.3 ? JobMiner : JobFarmer; // The enslaved work fields and mines.
		const double Draw = PersonDraw(P.Id, 2);
		if (Draw < S->FarmShare) return Has(S->Known, SkillNamed("farming")) ? JobFarmer : JobHerder;
		static const std::pair<int, Job> Open[] = {{SkillNamed("pottery"), JobCraftsman}, {SkillNamed("writing"), JobScribe}, {SkillNamed("money"), JobMerchant},
			{SkillNamed("medicine"), JobDoctor}, {SkillNamed("steam engines"), JobMiner}, {SkillNamed("factories"), JobFactoryWorker},
			{SkillNamed("electricity"), JobEngineer}, {SkillNamed("universities"), JobScientist}, {SkillNamed("computers"), JobProgrammer}};
		Job Choices[16];
		int N = 0;
		for (const auto& [Skill, J] : Open)
			if (Has(S->Known, Skill)) Choices[N++] = J;
		if (S->Enemy || S->Tier >= Kingdom) Choices[N++] = JobSoldier;
		if (S->Faith) Choices[N++] = JobPriest;
		if (S->Schools) Choices[N++] = JobTeacher;
		if (N == 0) return JobCraftsman;
		if (Has(S->Known, SkillNamed("factories"))) Choices[N++] = JobFactoryWorker; // Industry employs the most.
		return Choices[static_cast<int>((Draw - S->FarmShare) / std::max(1e-6, 1.0 - S->FarmShare) * N) % N];
	}
	// The political view a grown person holds (an Ideology, 0 for keeping the old ways), from their
	// work, station, reading and faith; it shifts a little with each new leader.
	int ViewOf(const Npc& P) const
	{
		const Camp* C = Camps.empty() ? nullptr : &Camps[CampSlot(P.Camp)];
		const Polity* S = C && C->State ? StateById(C->State) : nullptr;
		if (!S || P.AgeYears() < 18.0) return 0;
		static const int Factories = SkillNamed("factories"), Solar = SkillNamed("solar power");
		const int J = JobOf(P);
		const bool Reader = Reads(P);
		double W[6] = {1.0 + (P.Status == 3 ? 2.0 : 0.0) + (!C->Faith.empty() && !Reader ? 1.0 : 0.0), Reader ? 1.0 + (P.Status == 2 ? 1.0 : 0.0) : 0.0,
			S->Tier >= Nation ? 1.0 : 0.0, Has(S->Known, Factories) && P.Status <= 1 ? 1.0 + (J == JobFactoryWorker || J == JobMiner ? 1.5 : 0.0) : 0.0,
			J == JobSoldier || S->Enemy ? 0.7 : 0.0, Reader && Has(S->Known, Solar) ? 0.6 : 0.0};
		const double Total = W[0] + W[1] + W[2] + W[3] + W[4] + W[5];
		double Draw = PersonDraw(P.Id, 5u + static_cast<uint64_t>(S->Rulers)) * Total;
		for (int v = 0; v < 6; ++v)
			if ((Draw -= W[v]) < 0.0) return v;
		return 0;
	}
	// Grown people in a state holding each view, counting only those allowed to vote if Voters is set
	// (in a republic the well-off; in a democracy everyone, women once they have the vote).
	std::array<int, 6> Views(const Polity& S, bool Voters) const
	{
		std::array<int, 6> N{};
		for (const Npc& P : Npcs)
		{
			if (P.AgeYears() < 18.0 || Camps[CampSlot(P.Camp)].State != S.Id) continue;
			if (Voters && ((S.Gov == Republic && P.Status < 2) || (P.Female && S.Rights < 3) || P.Status == 0)) continue;
			++N[static_cast<size_t>(ViewOf(P))];
		}
		return N;
	}
	int ProtestsSoFar() const { return Protests; }
	long long InheritancesSoFar() const { return Inheritances; }
	long long DivorcesSoFar() const { return Divorces; }
	double MarriedShareOfAdults() const { return MarriedShare; }
	// The biggest family line alive: its founder's name and how many belong to it.
	std::pair<uint16_t, int> BiggestLine() const
	{
		std::unordered_map<uint16_t, int> N;
		for (const Npc& P : Npcs)
			if (P.Line) ++N[P.Line];
		std::pair<uint16_t, int> Best{0, 0};
		for (const auto& [Line, Count] : N)
			if (Count > Best.second || (Count == Best.second && Line < Best.first)) Best = {Line, Count};
		return Best;
	}
	// Whether they can read: about the state's literacy, though fewer women before girls go to school.
	bool Reads(const Npc& P) const
	{
		if (Camps.empty() || P.AgeYears() < 6.0) return false;
		const Camp& C = Camps[CampSlot(P.Camp)];
		const Polity* S = C.State ? StateById(C.State) : nullptr;
		if (!S || !Has(C.Known, SkillNamed("writing"))) return false;
		const double Share = S->Rights >= 2 ? S->Literacy : (P.Female ? 0.3 : 1.7) * S->Literacy;
		return P.Status > 0 && PersonDraw(P.Id, 3) < Share * (P.Status == 3 ? 2.5 : P.Status == 2 ? 1.8 : 1.0); // The well-off are schooled first; the enslaved are kept from letters.
	}
	// Share of people in states at each station (0 enslaved .. 3 rich and powerful).
	double StationShare(int Status) const
	{
		long long All = 0, N = 0;
		for (const Npc& P : Npcs)
			if (!Camps.empty() && Camps[CampSlot(P.Camp)].State) ++All, N += P.Status == Status;
		return All ? static_cast<double>(N) / static_cast<double>(All) : 0.0;
	}
	int RisesInStation() const { return RisesLastYear; }
	// Share of grown people (15+) who can read, across the world.
	double WorldReaders() const
	{
		long long All = 0, Read = 0;
		for (const Npc& P : Npcs)
			if (P.AgeYears() >= 15.0) ++All, Read += Reads(P);
		return All ? static_cast<double>(Read) / static_cast<double>(All) : 0.0;
	}
	// How many grown people work at each job.
	std::array<int, JobCount> JobCounts() const
	{
		std::array<int, JobCount> N{};
		for (const Npc& P : Npcs) ++N[JobOf(P)];
		return N;
	}

	std::string StatesText() const
	{
		static const char* Lands[6] = {"Africa", "Asia", "Europe", "Australia", "the Americas", "elsewhere"};
		std::vector<const Polity*> List;
		for (const Polity& S : States) List.push_back(&S);
		std::sort(List.begin(), List.end(), [](const Polity* A, const Polity* B) { return A->Members != B->Members ? A->Members > B->Members : A->Id < B->Id; });
		std::string Out = std::to_string(States.size()) + " states (" + std::to_string(StatesFounded) + " founded since the first)\n\n";
		std::unordered_map<uint32_t, std::array<int, JobCount>> Work; // Grown workers by job, per state.
		for (const Npc& P : Npcs)
			if (const int J = JobOf(P); J != JobChild && J != JobPupil && J != JobElder && J != JobStudent && J != JobRetired)
				if (const uint32_t St = Camps.empty() ? 0u : Camps[CampSlot(P.Camp)].State) ++Work[St][J];
		char Buf[160];
		for (const Polity* S : List)
		{
			std::string N = StateName(*S);
			N[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(N[0])));
			std::snprintf(Buf, sizeof(Buf), ", a %s of %d bands and %d people (about %.0f on the real Earth's scale), founded in year %.0f\n", TierName(S->Tier), S->Bands, S->Members,
				S->RealPeople, S->Founded);
			Out += N + Buf;
			std::snprintf(Buf, sizeof(Buf), " near %.1f, %.1f in %s\n", S->Lat, S->Lon, Lands[RegionOf(S->Lat, S->Lon)]);
			Out += "  Capital: " + (S->City ? "the city of " + PersonName(S->City) + " (" + std::to_string(S->CapitalPeople) + " people)" : std::string("the ruler's camp")) + Buf;
			Out += "  Ruler: " + (S->Ruler ? PersonName(S->RulerName) + " #" + std::to_string(S->Ruler) : std::string("nobody")) + ", ruler number " +
				std::to_string(S->Rulers) + "; the next is " + (S->Rule == 0 ? "the ruler's eldest child" : "whoever the capital trusts most") + "\n";
			if (S->Faith && S->Faith <= BeliefLog.size())
			{
				const BeliefRecord& B = BeliefLog[S->Faith - 1];
				Out += "  State religion: \"" + SayWord(B.Word) + "\" (" + BeliefGloss(B.Subject, B.Claim, B.Practice) + ")" + (MoralGods(*S) ? "; its gods judge every deed" : "") + "\n";
			}
			if (S->House) Out += "  Ruling house: " + PersonName(S->House) + ", since ruler number " + std::to_string(S->HouseFrom) + (S->Wed && StateById(S->Wed) ? "; joined by marriage to " + StateName(*StateById(S->Wed)) : std::string()) + "\n";
			if (auto W = Work.find(S->Id); W != Work.end())
			{
				const int All = std::accumulate(W->second.begin(), W->second.end(), 0);
				std::vector<std::pair<int, int>> Top;
				for (int j = 0; j < JobCount; ++j)
					if (W->second[j]) Top.push_back({W->second[j], j});
				std::sort(Top.rbegin(), Top.rend());
				std::string Line;
				for (size_t k = 0; k < std::min<size_t>(5, Top.size()); ++k)
					Line += (k ? ", " : "") + std::string(JobName(Top[k].second)) + "s " + std::to_string(100 * Top[k].first / std::max(1, All)) + "%";
				Out += "  Work: " + Line + "\n";
			}
			if (S->Market > 0.0f) Out += "  Share market: worth " + std::to_string(static_cast<int>(S->Market * 100.0f)) + "% of when it opened; crashed " + std::to_string(S->Crashes) + " times\n";
			if (S->Orbit) Out += std::string("  Space: ") + SpaceStepName(S->Orbit) + "\n";
			if (S->Sport) Out += std::string("  Sport: ") + SportName(S->Sport) + (S->Medals ? "; won the world games " + std::to_string(S->Medals) + " times" : std::string()) + "\n";
			if (S->Marriage || S->Rights) Out += std::string("  Family: ") + MarriageName(S->Marriage) + "; women's rights: " + RightsName(S->Rights) + "\n";
			std::snprintf(Buf, sizeof(Buf), "  Crime: %.1f a year per 1,000 people%s%s%s%s%s%s\n", S->CrimeRate, S->Justice & 1 ? "; courts" : "", S->Justice & 2 ? ", police" : "", S->Justice & 4 ? ", prisons" : "", S->Justice & 8 ? ", a constitution" : "", S->Justice & 16 ? ", juries" : "", S->NoDeathPenalty ? ", no death penalty" : "");
			Out += Buf;
			if (S->Style) Out += "  Art: the " + PersonName(S->Style) + " style of " + ArtName(S->Art) + "\n";
			std::snprintf(Buf, sizeof(Buf), "  Tribute paid so far: %.0f kg of food; conquests: %d; wealth from trade: %.0f; richest band has %.1fx the food per head of the poorest\n",
				S->Treasury, S->Conquests, S->Wealth, S->Inequality);
			Out += Buf;
			std::string Traders;
			for (uint32_t P : S->Partners)
				if (const Polity* T = StateById(P)) Traders += (Traders.empty() ? "" : ", ") + StateName(*T);
			if (!Traders.empty()) Out += "  Trades with: " + Traders + "\n";
			std::snprintf(Buf, sizeof(Buf), "  Food costs %.2fx a good year; %.0f in coins; debts %.0f%s; %d guilds\n", S->Price, S->Coins, S->Debt,
				S->Slavery ? "; keeps slaves" : S->Abolished ? "; has abolished slavery" : "", Guilds(*S));
			Out += Buf;
			if (S->Script) Out += "  Writes in the " + PersonName(S->Script) + " script\n";
			std::snprintf(Buf, sizeof(Buf), "  People live %.0f years; welfare %.2f; %d hospitals%s\n", S->LifeExpectancy, S->Welfare, Hospitals(*S), Sanitation(*S) ? "; clean water and sewers" : "");
			Out += Buf;
			std::snprintf(Buf, sizeof(Buf), "  News travels by %s%s\n", MediumName(Medium(*S)), Medium(*S) >= 2 ? (FreePress(*S) ? "; the press is free" : "; the rulers control the press") : "");
			Out += Buf;
			if (S->Ideology || S->Revolutions) Out += "  Idea most hold: " + std::string(IdeologyName(S->Ideology)) + "; revolutions: " + std::to_string(S->Revolutions) + "\n";
			std::snprintf(Buf, sizeof(Buf), "  Government: %s; taxes %.0f%% a year; %.0f officials; %d coups and %d civil wars so far\n", GovName(S->Gov), 100.0 * TaxRate(S->Gov),
				OfficialsPerBand(S->Known) * S->Bands, S->Coups, S->CivilWars);
			Out += Buf;
			if (S->Schools || S->Libraries || S->Universities)
				Out += "  Schools: " + std::to_string(S->Schools) + ", libraries: " + std::to_string(S->Libraries) + ", universities: " + std::to_string(S->Universities) + "; " +
					std::to_string(static_cast<int>(100.0f * S->Literacy)) + "% can read\n";
			if (const Polity* E = StateById(S->Enemy)) Out += "  At war with " + StateName(*E) + " for " + std::to_string(S->WarYears) + " years\n";
			std::string Friends;
			for (uint32_t A : S->Allies)
				if (const Polity* F = StateById(A)) Friends += (Friends.empty() ? "" : ", ") + StateName(*F);
			if (!Friends.empty()) Out += "  Allies: " + Friends + "\n";
			for (const std::string& L : S->Laws) Out += "  Law: " + L + "\n";
			Out += "\n";
		}
		return Out;
	}
	const std::vector<BeliefRecord>& AllBeliefs() const { return BeliefLog; }
	const std::vector<EcoEvent>& Firsts() const { return Events; }
	int Alive() const { return static_cast<int>(Npcs.size()); }
	// How many of one kind of human are alive.
	int AliveOfKind(int Kind) const
	{
		return static_cast<int>(std::count_if(Npcs.begin(), Npcs.end(), [Kind](const Npc& P) { return P.Kind == Kind; }));
	}

	int BandCount() const { return static_cast<int>(Camps.size()); }
	int MaxGeneration() const { return HighestGeneration; }
	long long TotalBirths() const { return Births; }
	long long TotalDeaths() const { return Deaths; }
	// Deaths by cause: old age and illness, predators, hunger, thirst, injuries.
	const std::array<long long, 5>& DeathCauses() const { return Causes; }
	long long HuntsWon() const { return Kills; }
	// Skills someone alive knows, and how many people know each.
	int SkillsKnown() const { return KnownNow.Count(); }
	SkillSet EverKnownSkills() const { return EverKnown; }
	SkillSet KnownSkills() const { return KnownNow; }
	// What the world's states can build with between them (bands outside states build no rockets).
	SkillSet StateSkills() const
	{
		SkillSet K = 0;
		for (const Polity& S : States) K |= S.Known;
		return K;
	}
	// Great plagues so far: years in which one sickness killed one in fifty of the world.
	int Pandemics() const { int N = 0; for (const Disease& D : Diseases) N += D.Waves; return N; }
	int DynastiesSoFar() const { return Dynasties; }
	int RoyalWeddingsSoFar() const { return RoyalWeddings; }
	int SuccessionWarsSoFar() const { return SuccessionWars; }
	long long MigrantsSoFar() const { return Migrants; }
	// Bands living in a state whose capital they can't understand: peoples far from their homeland's tongue.
	int DiasporaBands() const
	{
		int N = 0;
		for (const Camp& C : Camps)
			if (const Polity* S = C.State && !C.Members.empty() ? StateById(C.State) : nullptr)
				if (auto It = CampSlots.find(S->Capital); It != CampSlots.end() && C.Id != S->Capital && !Understand(C, Camps[static_cast<size_t>(It->second)])) ++N;
		return N;
	}
	int SpaceStates() const { return static_cast<int>(std::count_if(States.begin(), States.end(), [](const Polity& S) { return S.Orbit > 0; })); }
	// Groups of camps that can understand each other, counted greedily.
	int Languages() const { return static_cast<int>(LanguageCamps().size()); }

	// One camp for each group of camps that understand each other, with how many people speak it.
	std::vector<std::pair<const Camp*, int>> LanguageSpeakers() const
	{
		std::vector<std::pair<const Camp*, int>> Out;
		for (const Camp* F : LanguageCamps()) Out.push_back({F, 0});
		for (const Camp& C : Camps)
		{
			for (auto& L : Out)
			{
				if (Understand(C, *L.first))
				{
					L.second += static_cast<int>(C.Members.size());
					break;
				}
			}
		}
		std::sort(Out.begin(), Out.end(), [](const auto& A, const auto& B) { return A.second > B.second; });
		return Out;
	}

	const std::unordered_map<uint32_t, Notable>& NotablePeople() const { return Notables; }

	template <class A>
	void Serialize(A& Ar)
	{
		if (Ar.Version >= 2) Ar.Io(BaseSeed);
		Ar.Io(Dice), Ar.Io(NextId), Ar.Io(NextCampId), Ar.Io(HighestGeneration), Ar.Io(Births), Ar.Io(Deaths), Ar.Io(Kills), Ar.Io(Causes);
		AnyNpcChild = Births > 0;
		Ar.Io(Regions), Ar.Io(SpeciesHunted), Ar.Io(NextPopulationMark), Ar.Io(NextBandMark), Ar.Io(NextGenerationMark), Ar.Io(NextAgeMark);
		Ar.Io(AnyHunt), Ar.Io(AnyShare), Ar.Io(AnyDeathBy), Ar.Io(Arrivals), Ar.Io(HallOfFame);
		Ar.Io(Notables), Ar.Io(PlaceNames), Ar.Io(RecordBrain), Ar.Io(NextLanguageMark), Ar.Io(LanguageYear), Ar.Io(KnownNow), Ar.Io(EverKnown);
		Ar.Io(Gathered), Ar.Io(Npcs), Ar.Io(Camps), Ar.Io(Events);
		if (Ar.Version >= 2) Ar.Io(InventionLog);
		if (Ar.Version >= 3) Ar.Io(BeliefLog), Ar.Io(Shunned), Ar.Io(ReligionYear);
		if (Ar.Version >= 4) Ar.Io(KnownNames), Ar.Io(FirstLeader);
		if (Ar.Version >= 5) Ar.Io(AnyRefuge);
		if (Ar.Version >= 6) Ar.Io(AnyGrief);
		if (Ar.Version >= 7) Ar.Io(AnyStore), Ar.Io(AnyToolmaker);
		if (Ar.Version >= 8) Ar.Io(OthersStarted), Ar.Io(AnyMixedChild), Ar.Io(MetKinds);
		if (Ar.Version >= 9) Ar.Io(EverKept), Ar.Io(EverSown);
		if (Ar.Version >= 10) Ar.Io(Findable);
		if (Ar.Version >= 14) Ar.Io(States), Ar.Io(NextStateId), Ar.Io(StateDays), Ar.Io(TiersSeen), Ar.Io(NextStateMark), Ar.Io(StatesFounded), Ar.Io(AnyLaw);
		if (Ar.Version >= 15) Ar.Io(Diseases), Ar.Io(DiseaseDays), Ar.Io(DiseaseDeaths);
		if (Ar.Version >= 16) Ar.Io(AnyRoute), Ar.Io(AnySeaRoute), Ar.Io(WorldTrade);
		if (Ar.Version >= 17) Ar.Io(NextCityMark);
		if (Ar.Version >= 18) Ar.Io(Battles), Ar.Io(WarDead), Ar.Io(Refugees), Ar.Io(DeadliestBattle);
		if (Ar.Version >= 19) Ar.Io(NextWarmMark), Ar.Io(FuelRunningOut);
		if (Ar.Version >= 20) Ar.Io(Worn), Ar.Io(ForestCleared), Ar.Io(AnyCollapse);
		if (Ar.Version >= 21) Ar.Io(AnySchool), Ar.Io(AnyLibrary), Ar.Io(AnyUniversity);
		if (Ar.Version >= 22) Ar.Io(NextLifeMark);
		if (Ar.Version >= 23) Ar.Io(Colonies), Ar.Io(AnyVoyage);
		if (Ar.Version >= 24) Ar.Io(AnyCalendar), Ar.Io(AnyFestival), Ar.Io(AnyMonument), Ar.Io(Library);
		if (Ar.Version >= 25) Ar.Io(GovSeen);
		if (Ar.Version >= 26) Ar.Io(IdeasSeen), Ar.Io(AnyMission), Ar.Io(AnyRevolution);
		if (Ar.Version >= 27) Ar.Io(AnySlavery), Ar.Io(AnyAbolition);
		if (Ar.Version >= 28) Ar.Io(DisasterDead), Ar.Io(Struck), Ar.Io(DisastersSeen);
		if (Ar.Version >= 31) Ar.Io(AnyScript);
		if (Ar.Version >= 32) Ar.Io(NextRealMark);
		if (Ar.Version >= 33) Ar.Io(HolyBooks), Ar.Io(AnySecular);
		if (Ar.Version >= 34) Ar.Io(ArtStyles), Ar.Io(ArtsSeen);
		if (Ar.Version >= 35) Ar.Io(TreatyYear);
		if (Ar.Version >= 36) Ar.Io(AnyPark);
		if (Ar.Version >= 37) Ar.Io(Crimes), Ar.Io(CrimeDead), Ar.Io(JusticeSeen);
		if (Ar.Version >= 38) Ar.Io(FamilySeen);
		if (Ar.Version >= 39) Ar.Io(SportsSeen), Ar.Io(WorldGames), Ar.Io(LastGames);
		if (Ar.Version >= 40) Ar.Io(FaminesAll), Ar.Io(ReliefKg), Ar.Io(AnyRelief), Ar.Io(AnyGreen);
		if (Ar.Version >= 41) Ar.Io(SpaceSeen), Ar.Io(AnySpaceRace);
		if (Ar.Version >= 42) Ar.Io(Migrants), Ar.Io(AnyMigration);
		if (Ar.Version >= 43) Ar.Io(Dynasties), Ar.Io(RoyalWeddings), Ar.Io(SuccessionWars);
		if (Ar.Version >= 44) Ar.Io(CrashesAll), Ar.Io(Hyperinflations), Ar.Io(AnyExchange);
		if (Ar.Version >= 45) Ar.Io(Executions), Ar.Io(AnyAbolishedDeath), Ar.Io(WorldCourt);
		if (Ar.Version >= 47) Ar.Io(AnyCompulsory);
		if (Ar.Version >= 50) Ar.Io(Protests);
		if (Ar.Version >= 51) Ar.Io(Inheritances);
		if (Ar.Version >= 52) Ar.Io(Divorces);
		if (Ar.Version >= 60) Ar.Io(Ruins);
		if (Ar.Version >= 61) Ar.Io(WaterSeen);
		else if (Ar.IsReading()) WaterSeen = 0xFF; // An old world has long passed these steps; don't announce them now.
		if (Ar.Version >= 63) Ar.Io(AnyMoralGods);
		if (Ar.Version >= 64) Ar.Io(AnyMusic);
		if (Ar.Version >= 65) Ar.Io(Relics), Ar.Io(History);
		else if (Ar.IsReading()) // Start the history book from what the world already remembers.
		{
			for (const EcoEvent& E : Events)
			{
				if (E.Text.find(" falls, ") != std::string::npos) History.push_back({E.Year, HistoryEntry::CultureFalls, 4.0f, E.Text});
				else if (E.Text.find("first") != std::string::npos || E.Text.find("First") != std::string::npos) History.push_back({E.Year, HistoryEntry::GreatEvent, 2.5f, E.Text});
			}
		}
		else if (Ar.IsReading()) AnyMusic = true;
		else if (Ar.IsReading()) AnyMoralGods = true; // Don't announce the first in a world long past it.
		if (Ar.Version >= 62) Ar.Io(Rumours), Ar.Io(Debunked), Ar.Io(MediaSeen);
		else if (Ar.IsReading()) MediaSeen = 0xFF;
		if (Ar.Version >= 48) Ar.Io(FarmSeen);
		else if (Ar.IsReading()) FarmSeen = 0x3F; // An old world has long passed these steps; don't announce them all at once.
		if (Ar.Version >= 46) Ar.Io(HolyWars), Ar.Io(Conversions), Ar.Io(Reformations), Ar.Io(Persecuted), Ar.Io(AnyTolerance);
		else if (Ar.IsReading()) NextRealMark = -1.0; // Set from the world as it is, so an old save doesn't announce every mark at once.
		if (Ar.Version >= 30) Ar.Io(WorldWars), Ar.Io(NuclearWars), Ar.Io(InWorldWar), Ar.Io(AnyBomb), Ar.Io(AnyWeb), Ar.Io(AnyAI), Ar.Io(LeagueYear);
		if (Ar.IsReading()) BirthsAtCensus = -1;
		if (Ar.IsReading())
		{
			IndexCamps();
			LandClimate = -1;
			TallyStates();
			for (Polity& S : States)
			{
				auto It = CampSlots.find(S.Capital);
				if (It != CampSlots.end()) S.Lat = Camps[static_cast<size_t>(It->second)].Lat, S.Lon = Camps[static_cast<size_t>(It->second)].Lon;
			}
		}
	}

	// Notes in the history that the world was carried on from a save, maybe by newer code.
	void NoteResumed(uint32_t Version) { AddEvent("Carried on from a save made by save format " + std::to_string(Version)); }
	// What the first people to reach each land called it: Africa, Asia, Europe, Australia, the Americas, new land.
	const std::array<std::string, 6>& LandNames() const { return PlaceNames; }

	// The life stories of everyone who made a difference, in the order they first did.
	std::string StoriesText() const
	{
		std::vector<const Notable*> List;
		for (const auto& [Id, N] : Notables) List.push_back(&N);
		std::sort(List.begin(), List.end(), [](const Notable* A, const Notable* B) { return A->Id < B->Id; });
		auto Who = [&](uint32_t Id) -> std::string
		{
			if (Id == 0) return "unknown";
			auto It = Notables.find(Id);
			auto Nm = KnownNames.find(Id);
			return (Nm != KnownNames.end() ? PersonName(Nm->second) + " " : std::string()) + "#" + std::to_string(Id) +
				(It != Notables.end() ? " (has a story here)" : "");
		};
		std::string Out;
		char Line[256];
		for (const Notable* N : List)
		{
			std::snprintf(Line, sizeof(Line), "#%u, a %s%s of generation %d with a %d-neuron brain, born about year %.0f\n", N->Id,
				N->Kind ? (std::string(OtherKinds()[N->Kind].Name) + " ").c_str() : "", N->Female ? "woman" : "man",
				N->Generation, N->Brain, N->BornYear);
			Out += (N->Name ? PersonName(N->Name) + " " : std::string()) + Line;
			Out += "  Mother " + Who(N->Mother) + ", father " + Who(N->Father) + "\n";
			// Ancestors with stories of their own, a few generations back.
			std::string Line2;
			uint32_t Up[2] = {N->Mother, N->Father};
			for (int Side = 0; Side < 2; ++Side)
			{
				uint32_t Id = Up[Side];
				for (int Depth = 1; Depth <= 4 && Id; ++Depth)
				{
					auto It = Notables.find(Id);
					if (It == Notables.end()) break;
					static const char* Rel[2][4] = {{"mother", "grandmother", "great-grandmother", "great-great-grandmother"},
						{"father", "grandfather", "great-grandfather", "great-great-grandfather"}};
					Line2 += std::string(Line2.empty() ? "" : ", ") + Rel[Side][Depth - 1] + " #" + std::to_string(Id);
					Id = Side == 0 ? It->second.Mother : It->second.Father;
				}
			}
			if (!Line2.empty()) Out += "  Notable ancestors: " + Line2 + "\n";
			if (!N->Speech.empty()) Out += "  Spoke a language where water is \"" + N->Speech + "\"\n";
			for (const std::string& D : N->Deeds) Out += "  " + D + "\n";
			if (!N->Partners.empty())
			{
				Out += "  Had children with ";
				for (size_t k = 0; k < N->Partners.size(); ++k) Out += (k ? ", " : "") + Who(N->Partners[k]);
				Out += "\n";
			}
			Out += "  " + std::to_string(N->Children.size()) + (N->Children.size() == 1 ? " child" : " children");
			for (size_t c = 0; c < N->Children.size() && c < 12; ++c) Out += std::string(c ? ", " : ": ") + Who(N->Children[c]);
			Out += "\n";
			if (N->Dead)
			{
				Out += "  " + N->Death + "\n";
			}
			else
			{
				std::snprintf(Line, sizeof(Line), "  Still alive, last seen near %.0f, %.0f\n", N->LastLat, N->LastLon);
				Out += Line;
			}
			Out += "\n";
		}
		return Out;
	}

	// Each language's words, its biggest first, with their English meanings.
	std::string LanguagesText(int Most = 20) const
	{
		std::string Out;
		int n = 0;
		for (const auto& [C, Speakers] : LanguageSpeakers())
		{
			if (n++ >= Most) break;
			char Head[96];
			std::snprintf(Head, sizeof(Head), "Language %d: %d speakers, around %.0f, %.0f\n", n, Speakers, C->Lat, C->Lon);
			Out += Head;
			for (int w = 0; w < kWords; ++w)
			{
				Out += "  " + SayWord(C->Words[w]) + " = " + WordMeaning(w) + "\n";
			}
			for (const auto& [Key, Word] : C->Lexicon)
			{
				const uint32_t Id = Key & 0xFFFFFFu;
				const uint32_t Kind = Key >> 24;
				Out += "  " + SayWord(Word) + " = " + (Kind == 1u ? std::string(AllMaterials()[Id].Name) : Kind == 2u ? InventionGloss(Id) : std::string(Concepts()[Id])) + "\n";
			}
		}
		return Out;
	}

	// Things made from materials, in the order they were first made, with how many bands make them now.
	std::string InventionsText() const
	{
		std::vector<const InventionRecord*> List;
		for (const auto& [Id, R] : InventionLog) List.push_back(&R);
		std::sort(List.begin(), List.end(), [](const InventionRecord* A, const InventionRecord* B) { return A->Year != B->Year ? A->Year < B->Year : A->Id < B->Id; });
		std::string Out;
		for (const InventionRecord* R : List)
		{
			int Bands = 0;
			for (const Camp& C : Camps) Bands += HasInvention(C, R->Id);
			char Line[160];
			std::snprintf(Line, sizeof(Line), "Year %.0f near %.0f, %.0f: ", R->Year, R->Lat, R->Lon);
			Out += Line + InventionGloss(R->Id) + ", first called \"" + SayWord(R->Word) + "\". Made independently by " + std::to_string(R->Times) +
				(R->Times == 1 ? " band" : " bands") + "; " + (Bands ? "known by " + std::to_string(Bands) + " bands now" : "forgotten") + "\n";
		}
		return Out;
	}
	// Beliefs held now, most widely held first, with where they came from.
	std::string BeliefsText(int Most = 60) const
	{
		std::vector<int> Bands(BeliefLog.size() + 1, 0);
		for (const Camp& C : Camps)
		{
			for (uint32_t F : C.Faith) Bands[F] += 1;
		}
		std::vector<const BeliefRecord*> List;
		for (const BeliefRecord& B : BeliefLog)
		{
			if (Bands[B.Id] > 0) List.push_back(&B);
		}
		std::sort(List.begin(), List.end(), [&](const BeliefRecord* A, const BeliefRecord* B) { return Bands[A->Id] != Bands[B->Id] ? Bands[A->Id] > Bands[B->Id] : A->Id < B->Id; });
		std::string Out = std::to_string(List.size()) + " beliefs are held now; " + std::to_string(BeliefLog.size()) + " have ever been held. " +
			std::to_string(Shunned) + " times a band refused an invention because of what it believed.\n\n";
		int n = 0;
		for (const BeliefRecord* B : List)
		{
			if (n++ >= Most) break;
			char Line[160];
			std::snprintf(Line, sizeof(Line), "\"%s\", held by %d bands (at most %d), first taught in year %.0f near %.0f, %.0f",
				SayWord(B->Word).c_str(), Bands[B->Id], B->Peak, B->Year, B->Lat, B->Lon);
			Out += Line;
			if (B->Parent) Out += ", broke away from \"" + SayWord(BeliefOf(B->Parent).Word) + "\"";
			Out += "\n  " + BeliefGloss(B->Subject, B->Claim, B->Practice) + "\n";
		}
		return Out;
	}
	int BeliefsHeld() const
	{
		std::vector<uint32_t> All;
		for (const Camp& C : Camps) All.insert(All.end(), C.Faith.begin(), C.Faith.end());
		std::sort(All.begin(), All.end());
		return static_cast<int>(std::unique(All.begin(), All.end()) - All.begin());
	}
	// Beliefs held by at least ten bands.
	int Religions() const
	{
		std::unordered_map<uint32_t, int> Bands;
		for (const Camp& C : Camps)
		{
			for (uint32_t F : C.Faith) Bands[F] += 1;
		}
		int N = 0;
		for (const auto& [Id, Count] : Bands) N += Count >= kReligionBands;
		return N;
	}
	int InventionsKnown() const
	{
		std::vector<uint32_t> All;
		for (const Camp& C : Camps) All.insert(All.end(), C.Inventions.begin(), C.Inventions.end());
		std::sort(All.begin(), All.end());
		return static_cast<int>(std::unique(All.begin(), All.end()) - All.begin());
	}

	std::vector<const Camp*> LanguageCamps() const
	{
		std::vector<const Camp*> Firsts;
		for (const Camp& C : Camps)
		{
			if (C.Members.empty()) continue;
			bool Found = false;
			for (const Camp* F : Firsts)
			{
				if (Understand(C, *F))
				{
					Found = true;
					break;
				}
			}
			if (!Found) Firsts.push_back(&C);
		}
		return Firsts;
	}
	static bool Understand(const Camp& A, const Camp& B)
	{
		if (A.Kind != B.Kind) return false;
		int Shared = 0;
		for (int w = 0; w < kWords; ++w) Shared += A.Words[w] == B.Words[w];
		return Shared * 2 >= kWords;
	}
	std::vector<int> SkillHolders() const
	{
		std::vector<int> Holders(AllSkills().size(), 0);
		for (const Npc& P : Npcs)
		{
			for (size_t k = 0; k < Holders.size(); ++k) Holders[k] += Knows(P.Skills, static_cast<int>(k));
		}
		return Holders;
	}

	// Hidden neurons: the biggest brain alive and the average.
	int BiggestBrain() const
	{
		int Most = 0;
		for (const Npc& P : Npcs) Most = std::max(Most, P.BrainSize());
		return Most;
	}
	// Average personality: how kind (share of food given when sharing) and how curious people are.
	double AverageKindness() const
	{
		double Sum = 0.0;
		for (const Npc& P : Npcs) Sum += P.Genes ? P.Genes->Kindness : 0.5f;
		return Npcs.empty() ? 0.0 : Sum / static_cast<double>(Npcs.size());
	}
	double AverageCuriosity() const
	{
		double Sum = 0.0;
		for (const Npc& P : Npcs) Sum += P.Genes ? P.Genes->Curiosity : 0.6f;
		return Npcs.empty() ? 0.0 : Sum / static_cast<double>(Npcs.size());
	}
	double AverageBrain() const
	{
		double Sum = 0.0;
		for (const Npc& P : Npcs) Sum += P.BrainSize();
		return Npcs.empty() ? 0.0 : Sum / static_cast<double>(Npcs.size());
	}

	// About how many people the whole world's land can feed.
	double LandCapacity()
	{
		if (SquareCapacity.empty())
		{
			MeasureLand();
		}
		double Total = 0.0;
		for (float V : SquareCapacity) Total += V;
		return Total;
	}
	// How many bands have started from scratch (1 = the first band is still going).
	int BandsStarted() const { return Arrivals; }
	// No new band arrives when everyone is gone (the run has passed today).
	void StopNewBands() { Settings.NewBandWhenGone = false; }

	// NPCs are kept in the order they were born, so ids only go up along the list.
	const Npc* Find(uint32_t Id) const
	{
		auto It = std::lower_bound(Npcs.begin(), Npcs.end(), Id, [](const Npc& P, uint32_t V) { return P.Id < V; });
		return It != Npcs.end() && It->Id == Id ? &*It : nullptr;
	}

	// Share of each action among adults, today.
	std::array<double, kBrainActions> ActionShareToday() const
	{
		std::array<double, kBrainActions> Share{};
		double Total = 0.0;
		for (const Npc& P : Npcs)
		{
			if (!P.IsChild())
			{
				Share[P.LastAction] += 1.0;
				Total += 1.0;
			}
		}
		for (double& S : Share)
		{
			S = Total > 0.0 ? S / Total : 0.0;
		}
		return Share;
	}

	// The output-layer weights an NPC actually decides with: inborn plus learned.
	static float OutputWeight(const Npc& P, int Hidden, int Act)
	{
		const int K = Hidden * kBrainActions + Act;
		return P.Genes->W2[K] + P.LearnedW2[K];
	}

	static float OutputBias(const Npc& P, int Act) { return P.Genes->B2[Act] + P.LearnedB2[Act]; }
	// Hard-wired homeostatic drives (hypothalamus and brainstem circuits no human is born without): hunger calls for food,
	// thirst for water, tiredness for rest, fear for cover, loneliness for company. Evolution and learning build on top.
	// How much of a region still works: its unsilenced neurons, full strength from Full of them.
	static float RegionReach(const Npc& P, int Region, int Full)
	{
		int Working = 0;
		for (int h = 0; h < P.Genes->Hidden(); ++h) Working += P.Genes->Region[static_cast<size_t>(h)] == Region && !Silenced(P, h);
		return std::min(1.0f, static_cast<float>(Working) / static_cast<float>(Full));
	}

	// The share of a region's neurons that are silenced (0 when it has none): what an injury or lesion took from it.
	static float Lost(const Npc& P, int Region)
	{
		int All = 0, Gone = 0;
		for (int h = 0; h < P.Genes->Hidden(); ++h)
			if (P.Genes->Region[static_cast<size_t>(h)] == Region) ++All, Gone += Silenced(P, h);
		return All ? static_cast<float>(Gone) / static_cast<float>(All) : 0.0f;
	}

	// Inborn urges. Body needs run through the hypothalamus and are dulled only where it is damaged; fear needs a
	// working amygdala and the pull of company a working social cortex, so lesions there change behaviour.
	static float Drive(const Npc& P, const std::array<float, kBrainInputs>& In, int Act)
	{
		// A damaged hypothalamus dulls hunger, thirst and tiredness (as lesions there do in animals); a whole one is untouched.
		const float Body = 1.0f - 0.75f * Lost(P, 0);
		switch (static_cast<Action>(Act))
		{
		case Action::Forage: return 3.0f * In[0] * Body;
		case Action::Drink: return (3.0f * In[1] + 16.0f * std::max(0.0f, In[1] - 0.7f) / 0.3f) * Body; // Dying of thirst overrides almost anything.
		case Action::Rest: return 2.0f * In[2] * Body;
		case Action::Hide: return 3.0f * In[3] * RegionReach(P, 1, 2);
		case Action::Socialize: return 1.5f * In[4] * RegionReach(P, 2, 2);
		default: return 0.0f;
		}
	}

	// Everything about one NPC's brain, as JSON, for viewing tools.
	std::string BrainJson(const Npc& P) const
	{
		std::string J = "{";
		J += "\"id\":" + std::to_string(P.Id) + ",\"generation\":" + std::to_string(P.Generation);
		J += ",\"female\":" + std::string(P.Female ? "true" : "false");
		J += ",\"age_years\":" + Num(P.AgeYears()) + ",\"sim_year\":" + Num(Eco->Years());
		J += ",\"children\":" + std::to_string(P.Children) + ",\"band_size\":" + std::to_string(P.BandSize);
		J += ",\"traits\":{\"learning_rate\":" + Num(P.Genes->LearningRate) + ",\"curiosity\":" + Num(P.Genes->Curiosity) +
			",\"imitation\":" + Num(P.Genes->Imitation) + ",\"hunting_skill\":" + Num(P.HuntSkill) + ",\"foraging_skill\":" + Num(P.ForageSkill) + "}";
		J += ",\"inputs\":[";
		for (int i = 0; i < kBrainInputs; ++i) J += std::string(i ? "," : "") + "\"" + InputName(i) + "\"";
		J += "],\"actions\":[";
		for (int a = 0; a < kBrainActions; ++a) J += std::string(a ? "," : "") + "\"" + ActionName(a) + "\"";
		// w1 is written [input][hidden], as before brains could grow.
		const int H = P.BrainSize();
		std::vector<float> W1(static_cast<size_t>(kBrainInputs) * H);
		for (int i = 0; i < kBrainInputs; ++i)
			for (int h = 0; h < H; ++h) W1[static_cast<size_t>(i) * H + h] = P.Genes->W1[static_cast<size_t>(h) * kBrainInputs + i];
		J += "],\"hidden_neurons\":" + std::to_string(H);
		J += ",\"w1\":" + Matrix(W1.data(), kBrainInputs, H);
		J += ",\"b1\":" + Matrix(P.Genes->B1.data(), 1, H);
		J += ",\"w2_inborn\":" + Matrix(P.Genes->W2.data(), H, kBrainActions);
		J += ",\"w2_learned\":" + Matrix(P.LearnedW2.data(), H, kBrainActions);
		J += ",\"b2_inborn\":" + Matrix(P.Genes->B2.data(), 1, kBrainActions);
		J += ",\"b2_learned\":" + Matrix(P.LearnedB2.data(), 1, kBrainActions);
		J += ",\"last_inputs\":" + Matrix(P.LastInputs.data(), 1, kBrainInputs);
		J += ",\"last_hidden\":" + Matrix(P.LastHidden.data(), 1, H);
		J += ",\"last_choice\":" + Matrix(P.LastChoice.data(), 1, kBrainActions);
		J += ",\"last_action\":\"" + std::string(ActionName(P.LastAction)) + "\"";
		J += ",\"skills\":[";
		bool AnySkill = false;
		for (size_t k = 0; k < AllSkills().size(); ++k)
		{
			if (Knows(P.Skills, static_cast<int>(k)))
			{
				J += std::string(AnySkill ? "," : "") + "\"" + AllSkills()[k].Name + "\"";
				AnySkill = true;
			}
		}
		J += "]";
		J += ",\"action_counts\":[";
		for (int a = 0; a < kBrainActions; ++a) J += std::string(a ? "," : "") + std::to_string(P.ActionCounts[a]);
		J += "],\"lab\":" + BrainLabJson(P) + "}";
		return J;
	}

	// ---- Brain lab: experiments on a real NPC's brain, for study ----------------------------

	// What the brain would choose in one situation: the chance of each action. One hidden neuron can be
	// clamped to a value (0 silences it, as a lesion; 1 drives it, as stimulation). Mirrors Decide.
	// ---- Body and rhythms, as a model's estimates ----
	// Relative power in the EEG bands (delta, theta, alpha, beta, gamma), from what the brain is doing: deep, slow waves in
	// tired rest, theta in exploring, replay and childhood, alpha in calm, beta in arousal and stress, gamma with busy neurons.
	static std::array<float, 5> EegBands(const Npc& P, const std::vector<float>& Hidden)
	{
		const bool Resting = P.LastAction == static_cast<int>(Action::Rest);
		float Busy = 0.0f;
		for (float H : Hidden) Busy += std::abs(H);
		Busy /= std::max<size_t>(1, Hidden.size());
		std::array<float, 5> B = {Resting ? 0.3f + 0.5f * P.Fatigue : 0.1f * P.Fatigue,
			(P.LastAction == static_cast<int>(Action::Explore) || Resting ? 0.25f : 0.1f) + (P.AgeYears() < 12.0 ? 0.2f : 0.0f),
			0.4f * (1.0f - P.Noradrenaline) * (1.0f - P.Fear), 0.5f * P.Noradrenaline + 0.2f * P.Cortisol, 0.4f * Busy};
		float Sum = 0.0f;
		for (float V : B) Sum += V;
		for (float& V : B) V /= std::max(1e-6f, Sum);
		return B;
	}
	// Puberty, earlier in girls and in the well fed; sex hormones ramp up over three years, fall sharply at menopause
	// in women and slowly in men. Growth hormone peaks in the teens and fades by about a seventh a decade.
	static float PubertyAge(const Npc& P) { return static_cast<float>((P.Female ? 10.5 : 11.5) + 2.0 * PersonDraw(P.Id, 13) + 1.5 * (1.0 - P.Energy)); }
	static float SexHormone(const Npc& P)
	{
		const double Age = P.AgeYears(), On = PubertyAge(P);
		if (Age < On) return 0.05f;
		const double Rise = std::min(1.0, (Age - On) / 3.0);
		const double Fall = P.Female ? (Age > 50.0 ? 0.2 : 1.0) : std::max(0.3, 1.0 - std::max(0.0, Age - 40.0) / 60.0);
		return static_cast<float>(0.05 + 0.95 * Rise * Fall);
	}
	static float GrowthHormone(double Age) { return static_cast<float>(Age < 12.0 ? 0.5 + Age / 24.0 : Age < 20.0 ? 1.0 : std::max(0.15, 1.0 - (Age - 20.0) / 70.0)); }
	// The blood-brain barrier: leaky in infancy, weakening in old age.
	static float BarrierIntegrity(double Age) { return static_cast<float>(Age < 2.0 ? 0.6 + 0.2 * Age : Age < 60.0 ? 1.0 : std::max(0.5, 1.0 - (Age - 60.0) / 60.0)); }
	// Teenagers, flooded with sex hormones, take more risks.
	static float RiskTaking(const Npc& P) { const double Age = P.AgeYears(); return Age >= 12.0 && Age < 25.0 ? 0.2f * SexHormone(P) : 0.0f; }
	// Attention: how much each sense is driving the brain right now, and how focused it is (best at middling arousal).
	static std::array<float, kBrainInputs> Salience(const Npc& P, const std::array<float, kBrainInputs>& In)
	{
		const Genome& G = *P.Genes;
		std::array<float, kBrainInputs> S{};
		float Sum = 0.0f;
		for (int i = 0; i < kBrainInputs - 1; ++i) // Not the constant input.
		{
			for (int h = 0; h < G.Hidden(); ++h) S[i] += std::abs(In[i] * G.W1[static_cast<size_t>(h) * kBrainInputs + i]);
			Sum += S[i];
		}
		for (float& V : S) V /= std::max(1e-6f, Sum);
		return S;
	}
	// Higher cognition, tested on a copy of the brain: does each need call up the right act (problem solving), how settled
	// its calm choices are, how much the coming winter moves it to gather (planning), how much it is built to read and
	// copy others (theory of mind), how fast it learns, and its working-memory span; composite is their mean, 0..1.
	std::array<float, 7> Cognition(const Npc& P) const
	{
		const auto Sits = BrainSituations(P);
		const int Right[] = {-1, static_cast<int>(Action::Forage), static_cast<int>(Action::Drink), static_cast<int>(Action::Rest), static_cast<int>(Action::Hide), static_cast<int>(Action::Socialize)};
		float Solve = 0.0f, Entropy = 0.0f;
		const auto Calm = Respond(P, Sits[0].second);
		for (int k = 1; k <= 5; ++k)
		{
			const auto C = Respond(P, Sits[static_cast<size_t>(k)].second);
			const int Want = Right[k];
			float Gain = C[Want] - Calm[Want];
			if (Want == static_cast<int>(Action::Forage)) Gain += C[static_cast<int>(Action::Hunt)] - Calm[static_cast<int>(Action::Hunt)];
			Solve += Gain > 0.02f ? 0.2f : 0.0f;
		}
		for (float C : Calm) if (C > 0.0f) Entropy -= C * std::log2(C);
		const float Settled = 1.0f - Entropy / 3.0f;
		const auto Winter = Respond(P, Sits[8].second);
		const float Plan = std::clamp(0.5f + 5.0f * (Winter[0] + Winter[1] - Calm[0] - Calm[1]), 0.0f, 1.0f);
		int Social = 0;
		for (int h = 0; h < P.BrainSize(); ++h) Social += RegionOfNeuron(*P.Genes, h) == 2;
		const float Mind = std::clamp(0.5f * P.Genes->Imitation / 0.2f + 0.5f * static_cast<float>(Social) / std::max(1, P.BrainSize()) * 4.0f, 0.0f, 1.0f);
		const float Speed = std::clamp(P.Genes->LearningRate * AgeGain(P.AgeYears()) * (P.Conditions & Dementia ? 0.5f : 1.0f) / 0.1f, 0.0f, 1.0f);
		const float Span = static_cast<float>(WorkingSpan(P)) / 9.0f;
		return {Solve, Settled, Plan, Mind, Speed, Span, (Solve + Settled + Plan + Mind + Speed + Span) / 6.0f};
	}
	// Left- or right-handed (about 1 in 10 left), and how lopsided activity is between the halves (even neurons left, odd right).
	static bool LeftHanded(const Npc& P) { return PersonDraw(P.Id, 14) < 0.1; }
	static float Lateralization(const Npc& P)
	{
		float L = 0.0f, R = 0.0f;
		for (int h = 0; h < P.BrainSize(); ++h) (h % 2 ? R : L) += std::abs(P.LastHidden[static_cast<size_t>(h)]);
		return (L - R) / std::max(1e-6f, L + R);
	}

	// Their social network: friends (trust above 0.3) and rivals (below -0.3), apart from a spouse.
	static std::array<int, 2> FriendsAndRivals(const Npc& P)
	{
		std::array<int, 2> N{};
		for (int b = 0; b < Npc::kBonds; ++b)
			if (P.BondWith[b] && P.BondWith[b] != P.Spouse) N[0] += P.Trust[b] > 0.3f, N[1] += P.Trust[b] < -0.3f;
		return N;
	}
	// The Big Five personality traits (0..1), read from each brain, its chemistry and what it chooses, the way
	// a questionnaire would score them: openness from curiosity and exploring, conscientiousness from steady
	// attention and serotonin's patience, extraversion from seeking company and dopamine, agreeableness from
	// kindness and trust, neuroticism from cortisol, fear and the share of the brain given to the amygdala.
	static std::array<float, 5> BigFive(const Npc& P)
	{
		const auto C = [](double V) { return static_cast<float>(std::clamp(V, 0.0, 1.0)); };
		double Trust = 0.0;
		int Bonds = 0;
		for (int b = 0; b < Npc::kBonds; ++b)
			if (P.BondWith[b]) Trust += P.Trust[b], ++Bonds;
		int Amygdala = 0;
		for (int h = 0; h < P.BrainSize(); ++h) Amygdala += RegionOfNeuron(*P.Genes, h) == 1;
		const auto Share = [&](Action A) { return P.LastChoice[static_cast<int>(A)]; };
		return {C(0.7 * P.Genes->Curiosity / 2.0 + 0.3 * std::min(1.0f, 5.0f * Share(Action::Explore))),
			C(0.5 * Focus(P) + 0.5 * P.Serotonin),
			C(0.5 * std::min(1.0f, 2.0f * Share(Action::Socialize)) + 0.5 * P.Dopamine),
			C(0.5 * P.Genes->Kindness + 0.5 * (Bonds ? (Trust / Bonds + 1.0) / 2.0 : 0.5)),
			C(0.4 * P.Cortisol + 0.3 * P.Fear + 0.3 * std::min(1.0, 3.0 * Amygdala / std::max(1, P.BrainSize())))};
	}
	static float Focus(const Npc& P) { return std::max(0.0f, 1.0f - 4.0f * (P.Noradrenaline - 0.5f) * (P.Noradrenaline - 0.5f)) * (P.Drink > 0.3f ? 0.6f : 1.0f); }

	static std::array<float, kBrainActions> Respond(const Npc& P, const std::array<float, kBrainInputs>& In, int Neuron = -1, float Value = 0.0f, std::vector<float>* HiddenOut = nullptr)
	{
		const Genome& G = *P.Genes;
		std::vector<float> Hid(static_cast<size_t>(G.Hidden()));
		for (int h = 0; h < G.Hidden(); ++h)
		{
			float Sum = G.B1[h];
			for (int i = 0; i < kBrainInputs; ++i) Sum += In[i] * G.W1[static_cast<size_t>(h) * kBrainInputs + i];
			Hid[h] = h == Neuron ? Value : Silenced(P, h) ? 0.0f : std::tanh(Sum);
		}
		const std::array<float, kBrainActions> Pull = Recalled(P, In);
		std::array<float, kBrainActions> Out{};
		float Top = -1e9f, Total = 0.0f;
		for (int a = 0; a < kBrainActions; ++a)
		{
			float Sum = OutputBias(P, a) + ModulatorBias(P, a) + Pull[a] + Drive(P, In, a);
			for (int h = 0; h < G.Hidden(); ++h) Sum += Hid[h] * OutputWeight(P, h, a);
			Out[a] = Sum / (G.Curiosity * ArousalTemperature(P));
			Top = std::max(Top, Out[a]);
		}
		for (float& O : Out) Total += (O = std::exp(O - Top));
		const float Random = 0.04f * G.Curiosity * Unmyelinated(P);
		for (float& O : Out) O = (1.0f - Random) * O / Total + Random / kBrainActions;
		if (HiddenOut) *HiddenOut = Hid;
		return Out;
	}

	// The standard situations every brain is tested in: a calm day, then one need or lack pushed to the limit.
	std::vector<std::pair<std::string, std::array<float, kBrainInputs>>> BrainSituations(const Npc& P) const
	{
		std::array<float, kBrainInputs> Calm = {0.3f, 0.3f, 0.3f, 0.0f, 0.2f, 0.2f, 0.5f, 0.3f, 0.5f, 0.7f,
			static_cast<float>(std::clamp(P.AgeYears() / 70.0, 0.0, 1.0)), P.Health, std::clamp(static_cast<float>(P.BandSize) / 30.0f, 0.0f, 1.0f), 0.2f, P.HuntSkill, 0.0f, 0.3f, 1.0f};
		std::vector<std::pair<std::string, std::array<float, kBrainInputs>>> L = {{"calm", Calm}};
		const std::pair<const char*, int> Pushed[] = {{"starving", 0}, {"parched", 1}, {"exhausted", 2}, {"terrified", 3}, {"lonely", 4}, {"wants a mate", 5}, {"strangers near", 15}};
		for (const auto& [Name, i] : Pushed) { auto In = Calm; In[i] = 0.95f; L.emplace_back(Name, In); }
		auto Bare = Calm; Bare[6] = Bare[7] = 0.0f; L.emplace_back("no food around", Bare);
		auto Winter = Calm; Winter[9] = 0.0f; L.emplace_back("deep winter", Winter);
		L.emplace_back("last real day", P.LastInputs);
		return L;
	}

	// Functional anatomy: each hidden neuron is placed in the region whose senses drive it most, the way
	// a recording tells a neuroscientist what an area does. The action layer, where lessons are learned,
	// stands for the basal ganglia (striatum). Regions are read from the wiring, not built in.
	static constexpr int kRegions = 6;
	static const char* RegionName(int R)
	{
		static const char* Names[kRegions] = {"hypothalamus (hunger, thirst, tiredness, mating)", "amygdala (fear)", "social cortex (loneliness, company)",
			"sensory cortex and thalamus (food, game, water, season)", "brainstem (age, health, arousal)", "prefrontal cortex (mixed, integrating)"};
		return R >= 0 && R < kRegions ? Names[R] : "?";
	}
	static int RegionOfNeuron(const Genome& G, int H)
	{
		if (G.Region.size() == static_cast<size_t>(G.Hidden())) return G.Region[static_cast<size_t>(H)];
		static const int Group[kBrainInputs] = {0, 0, 0, 1, 2, 0, 3, 3, 3, 3, 4, 4, 2, 3, 3, 1, 2, 4};
		std::array<float, kRegions> Pull{};
		float Total = 0.0f;
		for (int i = 0; i < kBrainInputs; ++i)
		{
			const float W = std::abs(G.W1[static_cast<size_t>(H) * kBrainInputs + i]);
			Pull[Group[i]] += W, Total += W;
		}
		const int Top = static_cast<int>(std::max_element(Pull.begin(), Pull.begin() + 5) - Pull.begin());
		return Total > 0.0f && Pull[Top] >= 0.5f * Total ? Top : 5; // No region dominates: an integrating neuron.
	}
	// Excitatory if what it sends out is mostly positive, inhibitory if mostly negative (Dale's law: one sign per cell).
	static bool Excitatory(const Npc& P, int H)
	{
		float Sum = 0.0f;
		for (int a = 0; a < kBrainActions; ++a) Sum += OutputWeight(P, H, a);
		return Sum >= 0.0f;
	}
	std::string AnatomyJson(const Npc& P) const
	{
		const int H = P.BrainSize();
		std::array<int, kRegions> Count{};
		std::array<std::array<float, kBrainActions>, kRegions> ToActions{};
		std::array<std::array<float, kBrainInputs>, kRegions> FromSenses{};
		int Exc = 0, Dale = 0;
		std::vector<std::pair<float, int>> Hubs;
		for (int h = 0; h < H; ++h)
		{
			const int R = RegionOfNeuron(*P.Genes, h);
			++Count[R];
			float Strength = 0.0f, Pos = 0.0f, Neg = 0.0f;
			for (int a = 0; a < kBrainActions; ++a)
			{
				const float W = OutputWeight(P, h, a);
				ToActions[R][a] += W, Strength += std::abs(W), (W >= 0.0f ? Pos : Neg) += std::abs(W);
			}
			for (int i = 0; i < kBrainInputs; ++i)
			{
				const float W = P.Genes->W1[static_cast<size_t>(h) * kBrainInputs + i];
				FromSenses[R][i] += W, Strength += std::abs(W);
			}
			Exc += Excitatory(P, h);
			Dale += std::max(Pos, Neg) >= 0.8f * (Pos + Neg); // Nearly all its outputs share one sign.
			Hubs.emplace_back(Strength, h);
		}
		std::sort(Hubs.rbegin(), Hubs.rend());
		std::string J = "{\"note\":\"Regions are assigned from which senses drive each neuron most; learned output weights stand for the basal ganglia.\",\"regions\":[";
		for (int R = 0; R < kRegions; ++R)
		{
			J += std::string(R ? "," : "") + "{\"region\":\"" + RegionName(R) + "\",\"neurons\":" + std::to_string(Count[R]) + ",\"from_senses\":" + Matrix(FromSenses[R].data(), 1, kBrainInputs) +
				",\"to_actions\":" + Matrix(ToActions[R].data(), 1, kBrainActions) + "}";
		}
		J += "],\"neuron_regions\":[";
		for (int h = 0; h < H; ++h) J += std::string(h ? "," : "") + std::to_string(RegionOfNeuron(*P.Genes, h));
		J += "],\"neuron_types\":[";
		for (int h = 0; h < H; ++h) J += std::string(h ? "," : "") + (Excitatory(P, h) ? "\"excitatory\"" : "\"inhibitory\"");
		J += "],\"excitatory_share\":" + Num(static_cast<double>(Exc) / std::max(1, H)) + ",\"obeys_dales_law_share\":" + Num(static_cast<double>(Dale) / std::max(1, H)) + ",\"hubs\":[";
		for (size_t k = 0; k < std::min<size_t>(3, Hubs.size()); ++k) J += std::string(k ? "," : "") + std::to_string(Hubs[k].second);
		return J + "]}";
	}

	// How far apart two choices are: half the summed change in chances (0 the same, 1 completely different).
	static float ChoiceShift(const std::array<float, kBrainActions>& A, const std::array<float, kBrainActions>& B)
	{
		float D = 0.0f;
		for (int a = 0; a < kBrainActions; ++a) D += std::abs(A[a] - B[a]);
		return 0.5f * D;
	}

	// Each neuron's role (what drives it, what it drives), the brain's answers to the standard situations,
	// lesion and stimulation of every neuron and every sense, and tuning curves for every sense.
	std::string BrainLabJson(const Npc& P) const
	{
		const int H = P.BrainSize();
		const Genome& G = *P.Genes;
		const auto Sits = BrainSituations(P);
		std::vector<std::array<float, kBrainActions>> Base;
		for (const auto& S : Sits) Base.push_back(Respond(P, S.second));
		auto Probs = [](const std::array<float, kBrainActions>& A) { return Matrix(A.data(), 1, kBrainActions); };
		std::string J = "{\"note\":\"Tests run on a copy of this brain in fixed situations. Chances are of each action; shift is how much a change moves the choice (0 none, 1 completely).\"";
		J += ",\"reward_prediction_error_last\":" + Num(P.LastRpe) + ",\"reward_baseline\":" + Num(P.RewardBaseline) + ",\"wellbeing\":" + Num(P.Wellbeing);
		J += ",\"neuromodulators\":{\"dopamine\":" + Num(P.Dopamine) + ",\"serotonin\":" + Num(P.Serotonin) + ",\"cortisol\":" + Num(P.Cortisol) +
			",\"noradrenaline\":" + Num(P.Noradrenaline) + ",\"oxytocin\":" + Num(P.Oxytocin) + ",\"resting_level\":0.5,\"learning_gate\":" +
			Num((0.5f + P.Dopamine) * (1.0f - 1.5f * std::max(0.0f, P.Cortisol - 0.6f))) + ",\"choice_temperature\":" + Num(ArousalTemperature(P)) + ",\"bias_by_action\":[";
		for (int a = 0; a < kBrainActions; ++a) J += std::string(a ? "," : "") + Num(ModulatorBias(P, a));
		J += "]}";
		const auto Big = BigFive(P);
		J += ",\"big_five\":{\"openness\":" + Num(Big[0]) + ",\"conscientiousness\":" + Num(Big[1]) + ",\"extraversion\":" + Num(Big[2]) +
			",\"agreeableness\":" + Num(Big[3]) + ",\"neuroticism\":" + Num(Big[4]) + "}";
		// Who they are close to: the people they trust or distrust most, which the social cortex reads as loneliness and company.
		const auto Ties = FriendsAndRivals(P);
		J += ",\"social\":{\"spouse\":" + std::to_string(P.Spouse) + ",\"friends\":" + std::to_string(Ties[0]) + ",\"rivals\":" + std::to_string(Ties[1]) +
			",\"loneliness\":" + Num(P.Loneliness) + ",\"reputation\":" + Num(P.Reputation) + ",\"bonds\":[";
		for (int b = 0, n = 0; b < Npc::kBonds; ++b)
		{
			if (!P.BondWith[b]) continue;
			const char* Tie = P.BondWith[b] == P.Spouse ? "spouse" : P.Trust[b] > 0.3f ? "friend" : P.Trust[b] < -0.3f ? "rival" : "acquaintance";
			J += std::string(n++ ? "," : "") + "{\"id\":" + std::to_string(P.BondWith[b]) + ",\"trust\":" + Num(P.Trust[b]) + ",\"tie\":\"" + Tie + "\"}";
		}
		J += "]}";
		double Inborn = 0.0, Learned = 0.0;
		for (size_t k = 0; k < G.W2.size(); ++k) Inborn += std::abs(G.W2[k]), Learned += std::abs(P.LearnedW2[k]);
		int Cut = 0;
		for (float W : P.LearnedW2) Cut += W == 0.0f;
		J += ",\"plasticity\":{\"learning_gain_for_age\":" + Num(AgeGain(P.AgeYears())) + ",\"choice_noise_for_myelin\":" + Num(Unmyelinated(P)) +
			",\"pruning_now\":" + (P.AgeYears() >= 12.0 && P.AgeYears() < 25.0 ? "true" : "false") + ",\"silent_learned_synapses_share\":" + Num(static_cast<double>(Cut) / std::max<size_t>(1, P.LearnedW2.size())) + "}";
		J += ",\"memory\":{\"working_memory_span\":" + std::to_string(WorkingSpan(P)) + ",\"held_in_mind\":[";
		for (int k = 0; k < P.HeldCount; ++k) J += std::string(k ? "," : "") + "\"" + ActionName(P.Held[k]) + "\"";
		J += "],\"episodes\":[";
		for (size_t k = 0; k < P.Episodes.size(); ++k)
		{
			const Episode& E = P.Episodes[k];
			std::array<float, kBrainInputs> Cue{};
			for (int i = 0; i < kBrainInputs; ++i) Cue[i] = E.Cue[i] / 100.0f;
			J += std::string(k ? "," : "") + "{\"age_years\":" + Num(E.AgeDays / 365.0) + ",\"action\":\"" + ActionName(E.Act) + "\",\"surprise\":" + Num(E.Value) +
				",\"strength\":" + Num(E.Strength) + ",\"sleep_replays\":" + std::to_string(E.Replays) + ",\"senses\":" + Matrix(Cue.data(), 1, kBrainInputs) + ",\"likeness_to_now\":" + Num(Likeness(E, P.LastInputs)) + "}";
		}
		J += "],\"recall_pull_now\":" + Matrix(Recalled(P, P.LastInputs).data(), 1, kBrainActions) + "}";
		J += ",\"health\":{\"conditions\":[";
		bool AnyCondition = false;
		for (int b = 0; b < kBrainConditions; ++b)
			if (((P.Conditions >> b) & 1) || (b == 0 && Epileptic(P))) J += std::string(AnyCondition ? "," : "") + "\"" + BrainConditionName(b) + "\"", AnyCondition = true;
		J += "],\"seizures\":" + std::to_string(P.Seizures) + ",\"low_mood_days\":" + std::to_string(P.LowMoodDays) + ",\"blood_alcohol\":" + Num(P.Drink) +
			",\"alcohol_tolerance\":" + Num(P.Tolerance) + ",\"drug_addiction\":" + ((P.Conditions & DrugAddiction) ? "true" : "false") + ",\"drugs\":{";
		for (int K = 0; K < kDrugs; ++K) J += std::string(K ? "," : "") + "\"" + DrugName(K) + "\":{\"in_body\":" + Num(P.Dose[K]) + ",\"tolerance\":" + Num(P.Hooked[K]) + "}";
		J += "},\"silenced_neurons\":[";
		for (int h = 0, n = 0; h < P.BrainSize(); ++h) if (Silenced(P, h)) J += std::string(n++ ? "," : "") + std::to_string(h);
		J += "]},\"genetics\":{\"kind\":\"" + std::string(OtherKinds()[P.Kind].Name) + "\",\"neurons_from_genes\":" + std::to_string(G.Hidden()) + ",\"learning_rate\":" + Num(G.LearningRate) +
			",\"curiosity\":" + Num(G.Curiosity) + ",\"imitation\":" + Num(G.Imitation) + ",\"kindness\":" + Num(G.Kindness) + ",\"generation\":" + std::to_string(P.Generation) + "}";
		{
			const double Age = P.AgeYears();
			const auto Eeg = EegBands(P, P.LastHidden);
			const auto Sal = Salience(P, P.LastInputs);
			const double Rem = Age < 1.0 ? 0.5 : Age < 5.0 ? 0.3 : Age < 60.0 ? 0.2 : 0.15, Deep = std::clamp(0.3 - Age / 250.0, 0.03, 0.3);
			const double Need = Age < 1.0 ? 14.0 : Age < 6.0 ? 11.0 : Age < 13.0 ? 10.0 : Age < 18.0 ? 9.0 : Age < 65.0 ? 7.5 : 7.0;
			const double Chrono = 2.0 * PersonDraw(P.Id, 12) - 1.0 + (Age >= 13.0 && Age < 22.0 ? 1.5 : 0.0) - (Age > 60.0 ? 1.0 : 0.0); // Hours later than average.
			J += ",\"rhythms\":{\"note\":\"Model estimates from the brain's state, not a simulated EEG.\",\"eeg_relative_power\":{\"delta\":" + Num(Eeg[0]) + ",\"theta\":" + Num(Eeg[1]) +
				",\"alpha\":" + Num(Eeg[2]) + ",\"beta\":" + Num(Eeg[3]) + ",\"gamma\":" + Num(Eeg[4]) + "},\"chronotype_hours_late\":" + Num(Chrono) + "}";
			J += ",\"sleep\":{\"hours_needed\":" + Num(Need) + ",\"stage_shares\":{\"n1\":0.05,\"n2\":" + Num(0.95 - Rem - Deep) + ",\"n3_deep\":" + Num(Deep) + ",\"rem\":" + Num(Rem) +
				"},\"memories_replayed_in_sleep\":";
			int Replays = 0;
			for (const Episode& E : P.Episodes) Replays += E.Replays;
			J += std::to_string(Replays) + ",\"tiredness\":" + Num(P.Fatigue) + "}";
			J += ",\"hormones\":{\"puberty_age\":" + Num(PubertyAge(P)) + ",\"sex_hormone\":" + Num(SexHormone(P)) + ",\"growth_hormone\":" + Num(GrowthHormone(Age)) +
				",\"blood_glucose\":" + Num(P.Energy) + ",\"hydration\":" + Num(P.Water) + ",\"blood_brain_barrier\":" + Num(BarrierIntegrity(Age)) + ",\"risk_taking_push\":" + Num(RiskTaking(P)) + "}";
			const char* Stage = Age < 1.0 ? "infant" : Age < 12.0 ? "child" : Age < 25.0 ? "adolescent" : Age < 60.0 ? "adult" : "elder";
			J += ",\"development\":{\"stage\":\"" + std::string(Stage) + "\",\"critical_periods_open\":[";
			std::string Open;
			if (Age < 7.0) Open += "\"senses\"";
			if (Age < 12.0) Open += std::string(Open.empty() ? "" : ",") + "\"language\"";
			if (Age >= 10.0 && Age < 25.0) Open += std::string(Open.empty() ? "" : ",") + "\"social\"";
			J += Open + "],\"unborn_baby_brain_formed\":" + Num(P.PregnantDays >= 0.0 ? std::min(1.0, P.PregnantDays / 270.0) : 0.0) + "}";
			J += ",\"attention\":{\"focus\":" + Num(Focus(P)) + ",\"sense_salience\":" + Matrix(Sal.data(), 1, kBrainInputs) + "}";
			const auto Cog = Cognition(P);
			J += ",\"cognition\":{\"note\":\"Scores 0..1 from tests on a copy of the brain.\",\"problem_solving\":" + Num(Cog[0]) + ",\"settled_choices\":" + Num(Cog[1]) + ",\"planning\":" + Num(Cog[2]) +
				",\"theory_of_mind\":" + Num(Cog[3]) + ",\"learning_speed\":" + Num(Cog[4]) + ",\"working_memory\":" + Num(Cog[5]) + ",\"composite\":" + Num(Cog[6]) + "}";
			// Language areas: in most right-handers speech sits on the left, in a third of left-handers on the right.
			const bool SpeechRight = LeftHanded(P) && PersonDraw(P.Id, 15) < 0.3;
			int Words = 0;
			for (uint16_t W : Camps[CampSlot(P.Camp)].Words) Words += W != 0;
			J += ",\"hemispheres\":{\"handedness\":\"" + std::string(LeftHanded(P) ? "left" : "right") + "\",\"speech_side\":\"" + (SpeechRight ? "right" : "left") +
				"\",\"lateralization_now\":" + Num(Lateralization(P)) + ",\"band_words_for_broca_and_wernicke\":" + std::to_string(Words) + "}";
			J += ",\"cerebellum\":{\"hunting_skill\":" + Num(P.HuntSkill) + ",\"foraging_skill\":" + Num(P.ForageSkill) + "}";
			// Glia: about one per neuron, myelin following maturity; microglia roused by injury, infection and dementia.
			const bool Roused = (P.Conditions & (BrainInjury | Encephalitis | Dementia)) != 0;
			J += ",\"glia\":{\"astrocytes_per_neuron\":" + Num(1.0 + 0.2 * std::min(1.0, Age / 20.0)) + ",\"myelination\":" + Num(1.0 / Unmyelinated(P)) + ",\"microglia_active\":" + (Roused ? "true" : "false") +
				",\"adult_neurogenesis\":" + Num(std::max(0.0, 1.0 - Age / 80.0) * (1.0 - 0.5 * std::max(0.0f, P.Cortisol - 0.5f)) * (P.LastAction == static_cast<int>(Action::Explore) ? 1.2 : 1.0)) + "}";
			// The wiring as a graph: inputs to neurons to actions, with links stronger than 0.1 counted.
			int Links = 0, Possible = 0;
			for (float W : P.Genes->W1) Links += std::abs(W) > 0.1f, ++Possible;
			for (int h = 0; h < P.BrainSize(); ++h)
				for (int a = 0; a < kBrainActions; ++a) Links += std::abs(OutputWeight(P, h, a)) > 0.1f, ++Possible;
			struct Path { float W; int In, H, Act; };
			std::vector<Path> Paths;
			for (int h = 0; h < P.BrainSize(); ++h)
				for (int i = 0; i < kBrainInputs - 1; ++i)
					for (int a = 0; a < kBrainActions; ++a) Paths.push_back({P.Genes->W1[static_cast<size_t>(h) * kBrainInputs + i] * OutputWeight(P, h, a), i, h, a});
			std::partial_sort(Paths.begin(), Paths.begin() + std::min<size_t>(5, Paths.size()), Paths.end(), [](const Path& A, const Path& B) { return std::abs(A.W) > std::abs(B.W); });
			J += ",\"connectome\":{\"nodes\":" + std::to_string(kBrainInputs + P.BrainSize() + kBrainActions) + ",\"strong_links\":" + std::to_string(Links) + ",\"density\":" + Num(static_cast<double>(Links) / std::max(1, Possible)) +
				",\"mean_degree_per_neuron\":" + Num(static_cast<double>(Links) / std::max(1, P.BrainSize())) + ",\"strongest_pathways\":[";
			for (size_t k = 0; k < std::min<size_t>(5, Paths.size()); ++k)
				J += std::string(k ? "," : "") + "{\"sense\":" + std::to_string(Paths[k].In) + ",\"neuron\":" + std::to_string(Paths[k].H) + ",\"action\":\"" + ActionName(Paths[k].Act) + "\",\"strength\":" + Num(Paths[k].W) + "}";
			J += "]}";
		}
		J += ",\"learned_share_of_output_weights\":" + Num(Learned / std::max(1e-9, Inborn + Learned));
		J += ",\"situations\":[";
		for (size_t s = 0; s < Sits.size(); ++s) J += std::string(s ? "," : "") + "{\"name\":\"" + Sits[s].first + "\",\"inputs\":" + Matrix(Sits[s].second.data(), 1, kBrainInputs) + ",\"chances\":" + Probs(Base[s]) + "}";
		J += "],\"neurons\":[";
		for (int h = 0; h < H; ++h)
		{
			std::array<int, kBrainInputs> Order{};
			std::iota(Order.begin(), Order.end(), 0);
			const float* W = &G.W1[static_cast<size_t>(h) * kBrainInputs];
			std::sort(Order.begin(), Order.end(), [W](int A, int B) { return std::abs(W[A]) > std::abs(W[B]); });
			int Up = 0, Down = 0;
			for (int a = 1; a < kBrainActions; ++a)
			{
				if (OutputWeight(P, h, a) > OutputWeight(P, h, Up)) Up = a;
				if (OutputWeight(P, h, a) < OutputWeight(P, h, Down)) Down = a;
			}
			float Lesion = 0.0f, Stim = 0.0f;
			for (size_t s = 0; s < Sits.size(); ++s)
				Lesion += ChoiceShift(Base[s], Respond(P, Sits[s].second, h, 0.0f)) / Sits.size(), Stim += ChoiceShift(Base[s], Respond(P, Sits[s].second, h, 1.0f)) / Sits.size();
			J += std::string(h ? "," : "") + "{\"neuron\":" + std::to_string(h) + ",\"top_inputs\":[";
			for (int k = 0; k < 3; ++k) J += std::string(k ? "," : "") + "[\"" + InputName(Order[k]) + "\"," + Num(W[Order[k]]) + "]";
			J += "],\"drives\":[\"" + std::string(ActionName(Up)) + "\"," + Num(OutputWeight(P, h, Up)) + "],\"suppresses\":[\"" + ActionName(Down) + "\"," + Num(OutputWeight(P, h, Down)) + "]";
			J += ",\"activation_last\":" + Num(P.LastHidden[h]) + ",\"lesion_shift\":" + Num(Lesion) + ",\"stimulation_shift\":" + Num(Stim);
			J += ",\"lesioned_chances\":" + Probs(Respond(P, Sits[0].second, h, 0.0f)) + ",\"stimulated_chances\":" + Probs(Respond(P, Sits[0].second, h, 1.0f)) + "}";
		}
		J += "],\"senses\":[";
		for (int i = 0; i < kBrainInputs; ++i)
		{
			float Deaf = 0.0f;
			for (size_t s = 0; s < Sits.size(); ++s) { auto In = Sits[s].second; In[i] = 0.0f; Deaf += ChoiceShift(Base[s], Respond(P, In)) / Sits.size(); }
			J += std::string(i ? "," : "") + "{\"sense\":\"" + InputName(i) + "\",\"cut_shift\":" + Num(Deaf) + ",\"tuning\":[";
			for (int v = 0; v <= 4; ++v) { auto In = Sits[0].second; In[i] = 0.25f * v; J += std::string(v ? "," : "") + Probs(Respond(P, In)); }
			J += "]}";
		}
		J += "],\"tuning_levels\":[0,0.25,0.5,0.75,1],\"anatomy\":" + AnatomyJson(P) + "}";
		return J;
	}

	// The people whose brains are recorded day by day, like electrodes left in: the youngest, a grown
	// adult, the oldest and the biggest brain when recording began; each is followed until they die.
	static constexpr int kWatched = 4;
	static constexpr size_t kTraceLength = 300;
	std::string BrainTracesJson() const
	{
		static const char* Roles[kWatched] = {"youngest", "adult", "elder", "biggest brain"};
		std::string J = "{\"sim_year\":" + Num(Eco->Years()) + ",\"inputs\":[";
		for (int i = 0; i < kBrainInputs; ++i) J += std::string(i ? "," : "") + "\"" + InputName(i) + "\"";
		J += "],\"actions\":[";
		for (int a = 0; a < kBrainActions; ++a) J += std::string(a ? "," : "") + "\"" + ActionName(a) + "\"";
		J += "],\"neuromodulators\":[\"dopamine\",\"serotonin\",\"cortisol\",\"noradrenaline\",\"oxytocin\"],\"eeg\":[\"delta\",\"theta\",\"alpha\",\"beta\",\"gamma\"],\"people\":[";
		bool First = true;
		for (int w = 0; w < kWatched; ++w)
		{
			const auto T = Traces.find(Watched[w]);
			if (!Watched[w] || T == Traces.end()) continue;
			const Npc* P = Find(Watched[w]);
			J += std::string(First ? "" : ",") + "{\"role\":\"" + Roles[w] + "\",\"id\":" + std::to_string(Watched[w]) + ",\"alive\":" + (P ? "true" : "false");
			if (P) J += ",\"age_years\":" + Num(P->AgeYears()) + ",\"hidden_neurons\":" + std::to_string(P->BrainSize());
			J += ",\"steps\":[";
			for (size_t k = 0; k < T->second.Steps.size(); ++k)
			{
				const BrainStep& S = T->second.Steps[k];
				J += std::string(k ? "," : "") + "{\"day\":" + Num(S.Day) + ",\"days\":" + std::to_string(S.Days) + ",\"in\":" + Matrix(S.In.data(), 1, kBrainInputs) +
					",\"hidden\":" + Matrix(S.Hidden.data(), 1, static_cast<int>(S.Hidden.size())) + ",\"chances\":" + Matrix(S.Chances.data(), 1, kBrainActions) +
					",\"action\":\"" + ActionName(S.Action) + "\",\"rpe\":" + Num(S.Rpe) + ",\"wellbeing\":" + Num(S.Wellbeing) + ",\"neuromodulators\":" + Matrix(S.Mods.data(), 1, 5) + ",\"eeg\":" + Matrix(S.Eeg.data(), 1, 5) + "}";
			}
			J += "],\"life\":[";
			for (size_t k = 0; k < T->second.Life.size(); ++k)
			{
				const BrainYear& Y = T->second.Life[k];
				J += std::string(k ? "," : "") + "{\"sim_year\":" + Num(Y.Year) + ",\"age_years\":" + Num(Y.Age) + ",\"learned_weight_size\":" + Num(Y.Learned) +
					",\"learned_change_since_last\":" + Num(Y.Change) + ",\"mean_abs_rpe\":" + Num(Y.MeanRpe) + ",\"wellbeing\":" + Num(Y.Wellbeing) + ",\"top_action\":\"" + ActionName(Y.TopAction) + "\"}";
			}
			J += "]}";
			First = false;
		}
		return J + "]}";
	}

	// Brain statistics by kind of human, one CSV row each.
	static const char* BrainStatsHeader() { return "year,kind,people,mean_neurons,max_neurons,weight_sparsity,action_entropy_bits,learning_rate,curiosity,imitation,kindness,learned_share,mean_abs_rpe,dopamine,serotonin,cortisol,noradrenaline,oxytocin,hypothalamus,amygdala,social_cortex,sensory_cortex,brainstem,prefrontal,excitatory_share,episodes,memory_strength,sleep_replays,working_span,epilepsy,depression,ptsd,dementia,brain_injury,encephalitis,alcohol_addiction,silenced_neurons,seizures,eeg_delta,eeg_theta,eeg_alpha,eeg_beta,eeg_gamma,sex_hormone,growth_hormone,attention_focus,problem_solving,planning,theory_of_mind,cognition_composite,cognition_sd,left_handed,drug_addiction,tobacco_users,caffeine_users,opium_users,cannabis_users,friends,rivals,married,openness,conscientiousness,extraversion,agreeableness,neuroticism\n"; }
	std::string BrainStatsRows(int Year) const
	{
		struct Sum { int N = 0, Max = 0; double Neurons = 0, Sparse = 0, Entropy = 0, Rate = 0, Cur = 0, Imit = 0, Kind = 0, Learned = 0, Rpe = 0, Da = 0, Se = 0, Co = 0, Na = 0, Ox = 0, Exc = 0, Epi = 0, Mem = 0, Rep = 0, Span = 0, Silent = 0, Fits = 0, Tested = 0, Sex = 0, Growth = 0, Foc = 0, Solve = 0, Plan = 0, Mind = 0, Cog = 0, Cog2 = 0, Left = 0, Addicted = 0, Friends = 0, Rivals = 0, Married = 0; std::array<double, 5> Big{}; std::array<double, kDrugs> Users{}; std::array<double, 5> Eeg{}; std::array<double, kBrainConditions> Cond{}; std::array<double, kRegions> Reg{}; };
		std::vector<Sum> By(OtherKinds().size());
		for (const Npc& P : Npcs)
		{
			Sum& S = By[P.Kind];
			const Genome& G = *P.Genes;
			int Small = 0;
			for (float W : G.W1) Small += std::abs(W) < 0.1f;
			double E = 0.0, In = 0.0, Le = 0.0;
			for (float C : P.LastChoice) if (C > 0.0f) E -= C * std::log2(C);
			for (size_t k = 0; k < G.W2.size(); ++k) In += std::abs(G.W2[k]), Le += std::abs(P.LearnedW2[k]);
			++S.N, S.Max = std::max(S.Max, P.BrainSize()), S.Neurons += P.BrainSize(), S.Sparse += static_cast<double>(Small) / std::max<size_t>(1, G.W1.size()), S.Entropy += E;
			S.Rate += G.LearningRate, S.Cur += G.Curiosity, S.Imit += G.Imitation, S.Kind += G.Kindness, S.Learned += Le / std::max(1e-9, In + Le), S.Rpe += std::abs(P.LastRpe);
			for (int h = 0; h < P.BrainSize(); ++h) S.Reg[RegionOfNeuron(G, h)] += 1.0, S.Exc += Excitatory(P, h) / static_cast<double>(P.BrainSize());
			S.Da += P.Dopamine, S.Se += P.Serotonin, S.Co += P.Cortisol, S.Na += P.Noradrenaline, S.Ox += P.Oxytocin;
			S.Epi += P.Episodes.size(), S.Span += WorkingSpan(P), S.Fits += P.Seizures;
			S.Sex += SexHormone(P), S.Growth += GrowthHormone(P.AgeYears()), S.Foc += Focus(P), S.Left += LeftHanded(P), S.Addicted += (P.Conditions & DrugAddiction) != 0;
			for (int K = 0; K < kDrugs; ++K) S.Users[K] += P.Hooked[K] > 0.05f;
			const auto Ties = FriendsAndRivals(P);
			S.Friends += Ties[0], S.Rivals += Ties[1], S.Married += P.Spouse != 0;
			const auto Traits = BigFive(P);
			for (int t = 0; t < 5; ++t) S.Big[t] += Traits[t];
			if (P.Id % 10 == 0) // A sample, as the tests take time.
			{
				const auto Cg = Cognition(P);
				S.Solve += Cg[0], S.Plan += Cg[2], S.Mind += Cg[3], S.Cog += Cg[6], S.Cog2 += Cg[6] * Cg[6], S.Tested += 1;
			}
			const auto Bands = EegBands(P, P.LastHidden);
			for (int b = 0; b < 5; ++b) S.Eeg[b] += Bands[b];
			for (int b = 0; b < kBrainConditions; ++b) S.Cond[b] += ((P.Conditions >> b) & 1) || (b == 0 && Epileptic(P));
			for (int h = 0; h < P.BrainSize(); ++h) S.Silent += Silenced(P, h);
			for (const Episode& Ep : P.Episodes) S.Mem += Ep.Strength, S.Rep += Ep.Replays;
		}
		std::string Out;
		for (size_t k = 0; k < By.size(); ++k)
		{
			const Sum& S = By[k];
			if (!S.N) continue;
			const double N = S.N;
			char Line[400];
			std::snprintf(Line, sizeof(Line), "%d,%s,%d,%.2f,%d,%.3f,%.3f,%.4f,%.3f,%.3f,%.3f,%.3f,%.4f,%.3f,%.3f,%.3f,%.3f,%.3f\n", Year, OtherKinds()[k].Name, S.N, S.Neurons / N, S.Max, S.Sparse / N,
				S.Entropy / N, S.Rate / N, S.Cur / N, S.Imit / N, S.Kind / N, S.Learned / N, S.Rpe / N, S.Da / N, S.Se / N, S.Co / N, S.Na / N, S.Ox / N);
			Out += Line;
			Out.pop_back();
			for (double R : S.Reg) std::snprintf(Line, sizeof(Line), ",%.2f", R / N), Out += Line;
			std::snprintf(Line, sizeof(Line), ",%.3f,%.2f,%.3f,%.2f,%.2f", S.Exc / N, S.Epi / N, S.Mem / std::max(1.0, S.Epi), S.Rep / std::max(1.0, S.Epi), S.Span / N), Out += Line;
			for (double Cn : S.Cond) std::snprintf(Line, sizeof(Line), ",%.4f", Cn / N), Out += Line;
			std::snprintf(Line, sizeof(Line), ",%.3f,%.3f", S.Silent / N, S.Fits / N), Out += Line;
			for (double Bp : S.Eeg) std::snprintf(Line, sizeof(Line), ",%.3f", Bp / N), Out += Line;
			const double T = std::max(1.0, S.Tested), Mean = S.Cog / T;
			std::snprintf(Line, sizeof(Line), ",%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\n", S.Sex / N, S.Growth / N, S.Foc / N, S.Solve / T, S.Plan / T, S.Mind / T, Mean,
				std::sqrt(std::max(0.0, S.Cog2 / T - Mean * Mean)), S.Left / N), Out += Line;
			Out.pop_back();
			std::snprintf(Line, sizeof(Line), ",%.4f", S.Addicted / N), Out += Line;
			for (double U : S.Users) std::snprintf(Line, sizeof(Line), ",%.4f", U / N), Out += Line;
			std::snprintf(Line, sizeof(Line), ",%.3f,%.3f,%.4f", S.Friends / N, S.Rivals / N, S.Married / N), Out += Line;
			for (double B : S.Big) std::snprintf(Line, sizeof(Line), ",%.3f", B / N), Out += Line;
			Out += '\n';
		}
		return Out;
	}

	// ---- Simulation -------------------------------------------------------------------------

	// Call once per day, after Ecosystem::StepDay().
	void StepDay()
	{
		if (!RestartIfGone())
		{
			return;
		}
		Eco->RefreshIndex();
		SurviveBlast();
		WatchSky(1);
		RegrowGatherable();
		IndexCamps();
		SenseCamps(1);

		// Decide first, so everyone acts on the same picture of the day, then act.
		std::vector<int> Chosen(Npcs.size(), -1);
		std::vector<float> WellbeingBefore(Npcs.size(), 0.0f);
		std::vector<int> HuntersIn(Camps.size(), 0);
		for (size_t i = 0; i < Npcs.size(); ++i)
		{
			Npc& P = Npcs[i];
			Sense(P);
			WellbeingBefore[i] = WellbeingOf(P);
			if (P.IsChild() && FindCarer(i) >= 0)
			{
				continue;
			}
			Chosen[i] = Decide(P, Dice);
			if (Chosen[i] == static_cast<int>(Action::Hunt))
			{
				HuntersIn[CampSlot(P.Camp)] += 1;
			}
		}

		std::vector<double> Meat(Camps.size(), 0.0);
		for (size_t i = 0; i < Npcs.size(); ++i)
		{
			Npc& P = Npcs[i];
			const int Slot = CampSlot(P.Camp);
			Camp& C = Camps[Slot];
			P.Lat = C.Lat + P.OffsetLat;
			P.Lon = C.Lon + P.OffsetLon;
			if (Chosen[i] >= 0)
			{
				Act(i, C, Chosen[i], HuntersIn[Slot], Meat[Slot]);
			}
			else
			{
				BeCaredFor(i);
			}
		}

		for (size_t i = 0; i < Npcs.size(); ++i)
		{
			Npc& P = Npcs[i];
			const int Slot = CampSlot(P.Camp);
			if (Meat[Slot] > 0.0)
			{
				// Successful hunters bring the meat back to camp and everyone gets a share.
				const double Share = std::min(4.0, Meat[Slot] / static_cast<double>(std::max<size_t>(1, Camps[Slot].Members.size())));
				P.CarriedKg = static_cast<float>(std::min(10.0 * P.Own.Carry, P.CarriedKg + Share));
			}
			MaybeConceive(i, Chosen[i] == static_cast<int>(Action::Socialize));
			LiveThroughDay(P, Chosen[i]);
			UpdateLoneliness(P);
			if (Chosen[i] >= 0)
			{
				Learn(P, Chosen[i], WellbeingOf(P) - WellbeingBefore[i] + P.Pleasure);
				BrainHealth(P, Camps[CampSlot(P.Camp)], 1, Dice);
			}
			P.Pleasure = 0.0f;
			P.Wellbeing = P.Wellbeing * 0.95f + WellbeingOf(P) * 0.05f;
			Imitate(i);
		}
		RecordBrains(1);
		TallyWills();

		LearnSkills(1);
		Invent(1);
		Believe(1);
		DriftLanguages(1);
		BirthsAndDeaths();
		IndexCamps();
		Sicken(1);
		MoveCamps();
		SplitAndMergeCamps();
		KeepHerdsAndCrops(1);
		Govern(1);
		CheckFirsts();
	}

	// Moves people Days days in one go (up to 30), for long runs. Each NPC's brain decides once
	// for the whole span: half the days go to the action it picks, the rest are spread the way it
	// would choose on a typical day. Drinking and sleeping happen as needed along the way, and the
	// brain learns from how the span went. Coarser than StepDay() but much faster, and the brains
	// run on all CPU cores. Call after Ecosystem::Step(Days).
	void Step(int Days)
	{
		Days = std::clamp(Days, 1, 30);
		if (Days == 1)
		{
			StepDay();
			return;
		}
		if (!RestartIfGone())
		{
			return;
		}
		if (!Pool)
		{
			Pool = std::make_unique<WorkerPool>(Settings.Threads > 0 ? Settings.Threads - 1 : 0);
		}
		Eco->RefreshIndex();
		SurviveBlast();
		WatchSky(Days);
		RegrowGatherable(Days);
		IndexCamps();
		SenseCamps(Days);
		for (Camp& C : Camps)
		{
			C.BestWater = static_cast<float>(std::max(BestWaterNear(C.Lat, C.Lon), WaterFor(C, C.Lat, C.Lon)));
			FindForage(C);
		}

		const size_t Count = Npcs.size();
		std::vector<int> Carer(Count, -1);
		std::vector<int> Dependents(Count, 0);
		for (size_t i = 0; i < Count; ++i)
		{
			if (Npcs[i].IsChild())
			{
				Carer[i] = FindCarer(i);
				if (Carer[i] >= 0)
				{
					Dependents[static_cast<size_t>(Carer[i])] += 1;
				}
			}
		}
		std::vector<int> Chosen(Count, -1);
		std::vector<float> WellbeingBefore(Count, 0.0f);
		const uint64_t Today = static_cast<uint64_t>(Eco->Day());
		Pool->For(Count, [&](size_t i)
		{
			Npc& P = Npcs[i];
			Sense(P);
			WellbeingBefore[i] = WellbeingOf(P);
			if (Carer[i] < 0)
			{
				Rng Mine(BaseSeed ^ (Today * 0x9E3779B97F4A7C15ull) ^ (static_cast<uint64_t>(P.Id) * 0xBF58476D1CE4E5B9ull));
				Chosen[i] = Decide(P, Mine);
			}
		});

		// Share of the days each NPC spends on each action.
		std::vector<std::array<float, kBrainActions>> Shares(Count);
		std::vector<float> HuntersIn(Camps.size(), 0.0f);
		for (size_t i = 0; i < Count; ++i)
		{
			if (Chosen[i] >= 0)
			{
				for (int a = 0; a < kBrainActions; ++a)
				{
					Shares[i][a] = 0.5f * Npcs[i].LastChoice[a] + (a == Chosen[i] ? 0.5f : 0.0f);
				}
				HuntersIn[CampSlot(Npcs[i].Camp)] += Shares[i][static_cast<int>(Action::Hunt)];
			}
		}
		std::vector<double> Meat(Camps.size(), 0.0);
		HuntOverDays(Shares, HuntersIn, Meat, Days);
		std::vector<float> DailyFood(Count, 0.0f);
		std::vector<uint16_t> Occasional(Count, 0);
		Pool->For(Count, [&](size_t i)
		{
			Npc& P = Npcs[i];
			const Camp& C = Camps[CampSlot(P.Camp)];
			P.Lat = C.Lat + P.OffsetLat;
			P.Lon = C.Lon + P.OffsetLon;
			if (Chosen[i] >= 0)
			{
				Rng Mine(BaseSeed ^ (Today * 0xD1B54A32D192ED03ull) ^ (static_cast<uint64_t>(P.Id) * 0x9E3779B97F4A7C15ull));
				Occasional[i] = WorkOverDays(P, C, Shares[i], HuntersIn[CampSlot(P.Camp)], Days, DailyFood[i], Mine);
			}
		});
		std::vector<double> CampGathered(Camps.size(), 0.0);
		for (size_t i = 0; i < Count; ++i)
		{
			const int Slot = CampSlot(Npcs[i].Camp);
			CampGathered[Slot] += static_cast<double>(DailyFood[i]) * Days;
			// Things done now and then, which touch others: sharing, scouting and company.
			for (int a = 0; a < kBrainActions; ++a)
			{
				if (Occasional[i] & (1 << a))
				{
					double Unused = 0.0;
					Act(i, Camps[Slot], a, 0, Unused);
				}
			}
		}
		for (size_t c = 0; c < Camps.size(); ++c)
		{
			GatherFrom(Camps[c], CampGathered[c]);
		}

		// Everyone who fends for themselves lives through the span; what they don't eat is left over.
		std::vector<float> Spare(Count, 0.0f);
		std::vector<float> ExtraFound(Count, 0.0f), FromStore(Count, 0.0f);
		Pool->For(Count, [&](size_t i)
		{
			Npc& P = Npcs[i];
			const int Slot = CampSlot(P.Camp);
			const Camp& C = Camps[Slot];
			// Successful hunters bring the meat back to camp and everyone gets a share.
			const float MeatPerDay = static_cast<float>(std::min(4.0, Meat[Slot] / Days / static_cast<double>(std::max<size_t>(1, C.Members.size()))));
			if (Carer[i] < 0)
			{
				const float ForagePerDay = static_cast<float>(ForageYield(P, C));
				const float StoreShare = C.Store / static_cast<float>(std::max<size_t>(1, C.Members.size())); // An even share, so bands can eat side by side.
				Spare[i] = LiveThroughDays(P, &Shares[i], DailyFood[i], MeatPerDay, C.BestWater, Days, ForagePerDay, Dependents[i], &ExtraFound[i], StoreShare, &FromStore[i]);
			}
		});
		for (size_t i = 0; i < Count; ++i)
		{
			Camp& C = Camps[CampSlot(Npcs[i].Camp)];
			C.Store = std::max(0.0f, C.Store - FromStore[i]);
			if (ExtraFound[i] > 0.0f)
			{
				GatherFrom(Camps[CampSlot(Npcs[i].Camp)], ExtraFound[i]);
			}
		}
		// Young children are fed from what their carer and the camp have left over.
		for (size_t i = 0; i < Count; ++i)
		{
			if (Carer[i] >= 0)
			{
				BeCaredForDays(i, static_cast<size_t>(Carer[i]), Spare, Days);
			}
		}
		Pool->For(Count, [&](size_t i)
		{
			Npc& P = Npcs[i];
			if (Carer[i] < 0)
			{
				P.CarriedKg = std::min(10.0f * P.Own.Carry, Spare[i] * 0.85f);
			}
			UpdateLoneliness(P);
			if (Chosen[i] >= 0)
			{
				Learn(P, Chosen[i], WellbeingOf(P) - WellbeingBefore[i] + P.Pleasure, Days);
			}
			P.Pleasure = 0.0f;
			P.Wellbeing = P.Wellbeing * 0.95f + WellbeingOf(P) * 0.05f;
		});
		RecordBrains(Days);
		TallyWills();
		StoreFood(Carer, Spare, Days);
		// Courting and copying stay within a band, so bands take their turns side by side, each with
		// its own dice.
		InParallel(Camps.size(), [&](size_t Here)
		{
			Rng Mine(BaseSeed ^ (Today * 0x94D049BB133111EBull) ^ (static_cast<uint64_t>(Camps[Here].Id) * 0xBF58476D1CE4E5B9ull));
			for (int i : Camps[Here].Members)
			{
				const size_t I = static_cast<size_t>(i);
				MaybeConceive(I, Chosen[I] >= 0 && Mine.Chance(OverDays(Shares[I][static_cast<int>(Action::Socialize)], Days)), Days, Mine);
				Imitate(I, Days, Mine);
				BrainHealth(Npcs[I], Camps[Here], Days, Mine);
			}
		});

		LearnSkills(Days);
		Invent(Days);
		Believe(Days);
		DriftLanguages(Days);
		BirthsAndDeaths(Days);
		IndexCamps();
		Sicken(Days);
		MoveCamps(Days);
		SplitAndMergeCamps(Days);
		KeepHerdsAndCrops(Days);
		Govern(Days);
		CheckFirsts();
	}

	// ---- Brain experiments (run_sim --experiment): never saved ----------------------------------
	// A treatment given to a random half of the people alive now, the other half the controls, so both
	// live in the same world. Spec is "lesion=R" (silence region R, 0-5 or the start of its RegionName), or
	// "curiosity=F", "learning=F" or "imitation=F" (scale that trait by F; children inherit it).
	// Returns false for a spec it doesn't know.
	bool Treat(const std::string& Spec)
	{
		const size_t Eq = Spec.find('=');
		const std::string What = Spec.substr(0, Eq);
		const char* Arg = Eq == std::string::npos ? "" : Spec.c_str() + Eq + 1;
		char* End = nullptr;
		double Value = std::strtod(Arg, &End);
		if (End == Arg || *End) // Not a number: a lesion may name its region ("amygdala", "sensory"...), anything else is refused.
		{
			Value = -1.0;
			for (int R = 0; What == "lesion" && *Arg && R < kRegions; ++R)
				if (std::string(RegionName(R)).rfind(Arg, 0) == 0) Value = R;
			if (Value < 0.0) return false;
		}
		if (What != "lesion" && What != "curiosity" && What != "learning" && What != "imitation") return false;
		if (What == "lesion" && (Value < 0.0 || Value >= kRegions)) return false;
		Groups.clear();
		for (Npc& P : Npcs)
		{
			const bool Treated = PersonDraw(P.Id, 31) < 0.5;
			Groups[P.Id] = Treated;
			if (!Treated) continue;
			if (What == "lesion")
			{
				for (int h = 0; h < std::min(32, P.BrainSize()); ++h)
					if (RegionOfNeuron(*P.Genes, h) == static_cast<int>(Value)) P.Lesions |= 1u << h;
				continue;
			}
			auto G = std::make_shared<Genome>(*P.Genes);
			const float F = static_cast<float>(Value);
			if (What == "curiosity") G->Curiosity *= F;
			else if (What == "learning") G->LearningRate *= F;
			else G->Imitation *= F;
			P.Genes = G;
		}
		return true;
	}

	// One CSV row per group (control, then treated): year, group, started, alive, mean wellbeing,
	// health and children of those alive, and the share of their choices given to each action.
	std::string ExperimentRows(int Year) const
	{
		std::string Out;
		for (int g = 0; g < 2; ++g)
		{
			int Started = 0, Alive = 0;
			double Well = 0.0, Health = 0.0, Kids = 0.0;
			std::array<double, kBrainActions> Share{};
			for (const auto& [Id, Treated] : Groups) Started += Treated == (g == 1);
			for (const Npc& P : Npcs)
			{
				const auto It = Groups.find(P.Id);
				if (It == Groups.end() || It->second != (g == 1)) continue;
				++Alive, Well += P.Wellbeing, Health += P.Health, Kids += P.Children;
				for (int a = 0; a < kBrainActions; ++a) Share[a] += P.LastChoice[a];
			}
			const double N = std::max(1, Alive);
			Out += std::to_string(Year) + (g ? ",treated," : ",control,") + std::to_string(Started) + "," + std::to_string(Alive) + "," + Num(Well / N) + "," + Num(Health / N) + "," + Num(Kids / N);
			for (int a = 0; a < kBrainActions; ++a) Out += "," + Num(Share[a] / N);
			Out += "\n";
		}
		return Out;
	}
	static std::string ExperimentHeader()
	{
		std::string H = "year,group,started,alive,wellbeing,health,children";
		for (int a = 0; a < kBrainActions; ++a)
		{
			std::string N = ActionName(a);
			for (char& c : N) c = c == ' ' ? '_' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			H += "," + N;
		}
		return H + "\n";
	}

	// ---- Thinking minds (see Minds.h) ----------------------------------------------------------

	struct ThoughtCounts
	{
		int Asked = 0, Answered = 0, Made = 0, Found = 0, Dreams = 0, Failed = 0, Unknown = 0;
		int NightDreams = 0; // Dreams told from memories replayed in sleep (Dreams are ideas ahead of their time).
	};
	const ThoughtCounts& Thoughts() const { return MindCounts; }

	// The law a ruler means: the one given, else what they wrote down, else a thought that says what all must do.
	static std::string LawMeant(const std::string& Law, const std::string& Written, const std::string& Thought)
	{
		if (Law.find(' ') != std::string::npos) return Law;
		if (Written.find(' ') != std::string::npos) return Written;
		return Thought.find(" must ") != std::string::npos || Thought.find(" should ") != std::string::npos ? Thought : Law;
	}

	// The most inventive adult in each of the Budget biggest bands thinks once with a real mind.
	// The mind sees only what its band knows, in plain words, with no names or dates from our
	// history; whatever it proposes is checked against the world's own rules: a material it has
	// never met is refused (and logged, as a possible leak from the model's own knowledge), a way of
	// working that needs a skill the band lacks is kept as a dream ahead of its time, and the rest
	// works or doesn't by the materials' properties. Returns one log line per thought.
	std::string Think(const Thinker& Mind, int Budget)
	{
		std::string Log;
		if (Budget <= 0 || Camps.empty()) return Log;
		std::vector<size_t> Order(Camps.size());
		for (size_t c = 0; c < Order.size(); ++c) Order[c] = c;
		const size_t Top = std::min(Order.size(), static_cast<size_t>(Budget));
		std::partial_sort(Order.begin(), Order.begin() + static_cast<std::ptrdiff_t>(Top), Order.end(),
			[&](size_t A, size_t B) { return Camps[A].Members.size() > Camps[B].Members.size(); });
		const auto& Skills = AllSkills();
		const auto& Ms = AllMaterials();
		const auto& Ws = AllWorkings();
		auto Lower = [](std::string S)
		{
			for (char& Ch : S) Ch = static_cast<char>(std::tolower(static_cast<unsigned char>(Ch)));
			while (!S.empty() && std::isspace(static_cast<unsigned char>(S.back()))) S.pop_back();
			while (!S.empty() && std::isspace(static_cast<unsigned char>(S.front()))) S.erase(S.begin());
			return S;
		};
		auto HasWord = [](const std::string& Text, const char* W) // W appears as whole words ("tin" is not in "hunting").
		{
			const size_t N = std::strlen(W);
			for (size_t At = Text.find(W); At != std::string::npos; At = Text.find(W, At + 1))
				if ((At == 0 || !std::isalpha(static_cast<unsigned char>(Text[At - 1]))) && (At + N == Text.size() || !std::isalpha(static_cast<unsigned char>(Text[At + N])))) return true;
			return false;
		};
		for (size_t t = 0; t < Top; ++t)
		{
			Camp& C = Camps[Order[t]];
			int Who = -1;
			double Best = -1.0;
			for (int i : C.Members)
			{
				const Npc& P = Npcs[static_cast<size_t>(i)];
				const double K = Smarts(P) * Smarts(P) * P.Genes->Curiosity;
				if (P.AgeYears() >= 15.0 && K > Best) Best = K, Who = i;
			}
			// Wherever the ruler lives in the realm, they do the thinking for it.
			const Polity* Realm = C.State ? StateById(C.State) : nullptr;
			for (int i : C.Members)
				if (Realm && Npcs[static_cast<size_t>(i)].Id == Realm->Ruler) Who = i;
			if (Who < 0) continue;
			Npc& P = Npcs[static_cast<size_t>(Who)];
			std::string Known, Toward, Met, Made, Ways;
			auto Add = [](std::string& To, const std::string& What) { To += (To.empty() ? "" : ", ") + What; };
			for (size_t k = 0; k < Skills.size(); ++k)
			{
				if (Knows(C.Known, static_cast<int>(k))) Add(Known, Skills[k].Name);
				else if (CanDiscover(C.Known, static_cast<int>(k))) Add(Toward, Skills[k].Name);
			}
			for (size_t m = 0; m < Ms.size(); ++m)
				if ((C.Met >> m) & 1u) Add(Met, Ms[m].Name);
			for (uint32_t Id : C.Inventions) Add(Made, InventionGloss(Id));
			for (size_t w = 0; w < Ws.size(); ++w)
			{
				std::string G = Ws[w].Gloss;
				for (const char* Key : {"{A}", "{B}"})
				{
					const size_t At = G.find(Key);
					if (At != std::string::npos) G.replace(At, 3, Key[1] == 'A' ? "X" : "Y");
				}
				Ways += "\n" + std::to_string(w + 1) + ". " + G;
			}
			const double Lat = std::abs(C.Lat);
			const char* Where = Lat < 15.0 ? "in hot lands near the middle of the world" : Lat < 35.0 ? "in warm lands" : Lat < 55.0 ? "in lands with cold winters" : "in cold lands with long, dark winters";
			const std::string Name = PersonName(P.Name);
			// What sets this person and moment apart, so minds don't all think the same thought.
			std::string Life;
			if (C.Leader == P.Id) Life += "Your band trusts you most and looks to you to lead. ";
			{
				const int J = JobOf(P);
				if (J == JobPupil) Life += "You go to school. ";
				else if (J == JobStudent) Life += "You study at the university. ";
				else if (J == JobRetired) Life += "You have stopped working and live on a pension. ";
				else if (J != JobChild && J != JobElder) Life += "You work as a " + std::string(JobName(J)) + ". ";
				if (Realm && Has(C.Known, SkillNamed("writing"))) Life += Reads(P) ? "You can read and write. " : "You cannot read or write. ";
				Life += DailyLife(P);
				if (P.Line) Life += "You belong to the family of " + PersonName(P.Line) + ". ";
				for (int i : C.Members)
					if (const Npc& W = Npcs[static_cast<size_t>(i)]; P.Spouse && W.Id == P.Spouse) Life += "You are married to " + PersonName(W.Name) + ". ";
				if (P.Genes) Life += std::string(P.Genes->Curiosity > 1.0f ? "You are curious and restless by nature. " : P.Genes->Curiosity < 0.4f ? "You like things done the way they always were. " : "") +
					(P.Genes->Kindness > 0.7f ? "You give freely to others. " : P.Genes->Kindness < 0.3f ? "You keep what is yours. " : "");
				if (const int V = ViewOf(P); Realm && P.AgeYears() >= 18.0) Life += V ? "You hold with " + std::string(IdeologyName(V)) + ". " : std::string(Has(Realm->Known, SkillNamed("printing")) ? "You hold to the old ways. " : "");
				if (Realm) Life += P.Status == 0 ? "You are enslaved: you work for others and cannot leave. " : P.Status == 3 ? "Your family is among the rich and powerful. " : P.Status == 2 ? "Your family is comfortable, neither rich nor poor. " : "";
			}
			if (P.Grief > 0.3f) Life += "You are grieving someone you loved. ";
			if (auto H = Heard.find(C.State); C.State && H != Heard.end()) Life += "News going round: " + H->second + ". ";
			if (C.DeathsLately > 2) Life += std::to_string(C.DeathsLately) + " of your people have died lately. ";
			if (C.SeenDanger > 0.5f) Life += "Dangerous animals are close to camp. ";
			if (Eco->IceCover() > 0.5) Life += "The winters have grown long and hard. ";
			if (Music(C)) Life += "In the evenings your band sings and dances around the fire. ";
			Life += C.Store > 50.0f * static_cast<float>(C.Members.size()) ? "Your band has plenty of food put by. " : C.Store > 0.0f ? "Your band has a little food put by. " : "Your band has no food put by. ";
			for (uint32_t F : C.Faith)
				for (const BeliefRecord& R : BeliefLog)
					if (R.Id == F) Life += "Your people believe: " + BeliefGloss(R.Subject, R.Claim, R.Practice) + ". ";
			if (const Polity* Home = C.State ? StateById(C.State) : nullptr; Home && MoralGods(*Home)) Life += "Your gods watch and judge every deed. ";
			// The person's place in a state, and what they could do about it.
			const bool Rules = Realm && Realm->Ruler == P.Id;
			std::string Deeds;
			if (Realm)
			{
				Life += "Your band belongs to " + StateName(*Realm) + ", " + std::to_string(Realm->Bands) + " bands and " + std::to_string(Realm->Members) +
					" people" + (Rules ? ", and you are its ruler. " : Realm->Ruler ? ", ruled by " + PersonName(Realm->RulerName) + ". " : ". ");
				if (Realm->Gov >= Aristocracy) Life += "It is a " + std::string(GovName(Realm->Gov)) + ". ";
				if (const Polity* E = StateById(Realm->Enemy)) Life += "It is at war with " + StateName(*E) + ". ";
				for (const std::string& L : Realm->Laws) Life += "One of its laws: " + L + ". ";
				Deeds = Rules ? "\"war\" (attack the nearest other state), \"peace\" (end a war), \"ally\" (make friends with the nearest other state), \"trade\" (send merchants to a new state), "
								"\"city\" (build a city as your capital), \"school\" (open a school), \"library\" (gather the state's writings), \"law\" (give a law, written in \"law\") or \"\""
							  : "\"rebel\" (lead your band to break away), \"revolt\" (rise up to overthrow the rulers), \"preach\" (spread your band's beliefs to the whole state) or \"\"";
			}
			else if (C.Leader == P.Id && (Has(C.Known, SkillNamed("villages")) || Has(C.Known, SkillNamed("farming"))))
			{
				Deeds = "\"found\" (unite the bands near you under your rule) or \"\"";
			}
			static const int WritingSkill = SkillNamed("writing");
			const bool Writes = Has(C.Known, WritingSkill) && P.AgeYears() >= 12.0 && (!Realm || Reads(P));
			std::vector<std::string>& Past = PastThoughts[P.Id];
			std::string Before;
			for (const std::string& T : Past) Before += "\n- \"" + T + "\"";
			// What comes back to them in sleep: their most replayed memories, for a dream to be made of.
			std::string Night;
			{
				std::vector<const Episode*> Kept;
				for (const Episode& Ep : P.Episodes) Kept.push_back(&Ep);
				std::sort(Kept.begin(), Kept.end(), [](const Episode* A, const Episode* B) { return A->Replays + A->Strength > B->Replays + B->Strength; });
				for (size_t k = 0; k < std::min<size_t>(2, Kept.size()); ++k) Night += "\n- " + EpisodeText(*Kept[k]);
			}
			const std::string Prompt = "You are " + Name + ", aged " + std::to_string(static_cast<int>(P.AgeYears())) + ", in a band of " +
				std::to_string(C.Members.size()) + " people living " + Where + ". " + Life + "\n" +
				(Before.empty() ? "" : "Things you have thought before:" + Before + "\nThink of something new this time, not the same idea again.\n") +
				(Night.empty() ? "" : "Memories that keep coming back to you in sleep:" + Night + "\n") +
				"Your band knows how to: " + (Known.empty() ? "nothing beyond what everyone is born knowing" : Known) + ".\n" +
				"Materials you have come across: " + (Met.empty() ? "none yet" : Met) + ".\n" +
				"Things your band has made: " + (Made.empty() ? "nothing yet" : Made) + ".\n" +
				"Ways anyone could try to work materials (X and Y stand for materials):" + Ways + "\n" +
				"Things your band could work toward learning next: " + (Toward.empty() ? "nothing" : Toward) + ".\n" +
				"Think as yourself about your band's life: food, danger, cold, children, the sick, the dead, your gods, your neighbours, "
				"or a better way to make something. You know only what is written here; do not use anything else you know. Speak "
				"plainly, as someone of your time would, with no modern words. Answer with one JSON object with the keys \"thought\" (one or two sentences in "
				"your own voice), \"way\" (the number of one way of working to try), \"material\" (a material you have come across, "
				"for X), \"material2\" (another one for Y, or \"\") and \"work_toward\" (one thing from the list to work toward, or \"\")" +
				(Night.empty() ? std::string() : std::string(", \"dream\" (one or two sentences: what you dreamed last night, made from those memories, or \"\")")) +
				(Writes ? std::string(", \"writing\" (if you wish, a few sentences you write down for others to read, or \"\") and \"kind\" (prayer, poem, story, law, record or philosophy)") : std::string()) +
				(Deeds.empty() ? std::string(".") : ", and \"deed\": one of " + Deeds + ".");
			++MindCounts.Asked;
			const std::string Answer = Mind(Prompt);
			if (Answer.empty()) continue;
			++MindCounts.Answered;
			std::string Thought = minds::JsonString(Answer, "thought");
			if (Thought.size() > 300) Thought.resize(300);
			if (!Thought.empty())
			{
				Past.push_back(Thought);
				if (Past.size() > 3) Past.erase(Past.begin());
			}
			if (MindCounts.Answered == 1 && !Thought.empty())
				AddEvent(Name + " has the first real thought anyone in the world has had: \"" + Thought + "\"");
			std::string Line = "Year " + std::to_string(static_cast<long long>(Eco->Years())) + " | " + Name + " (band of " +
				std::to_string(C.Members.size()) + ") thinks: \"" + Thought + "\"";
			if (std::string Dream = minds::JsonString(Answer, "dream"); !Night.empty() && Dream.size() >= 10)
			{
				if (Dream.size() > 300) Dream.resize(300);
				++MindCounts.NightDreams;
				Line += " | DREAMS: \"" + Dream + "\"";
			}

			// Something to make: a way of working and the materials for it.
			auto MaterialNamed = [&](const std::string& Text) -> int
			{
				const std::string L = Lower(Text);
				if (L.empty()) return -1;
				for (size_t m = 0; m < Ms.size(); ++m)
					if (L == Ms[m].Name) return static_cast<int>(m);
				// Everyone knows these, but they aren't materials the world lets anyone work.
				static const char* Everyday[] = {"water", "snow", "ice", "fire", "air", "earth", "mud", "dirt", "sand", "soil", "rain",
					"wind", "sun", "moon", "stars", "sky", "river", "sea", "grass", "leaves"};
				for (const char* E : Everyday)
					if (L == E) return -1;
				// "bone, reinforced with sinew" or "twisted sinew": the first material it names, those the band has met first.
				int Inside = -1;
				for (size_t m = 0; m < Ms.size(); ++m)
					if (HasWord(L, Ms[m].Name) && (Inside < 0 || (((C.Met >> m) & 1u) && !((C.Met >> Inside) & 1u)))) Inside = static_cast<int>(m);
				if (Inside >= 0) return Inside;
				// "Stone", "wood", "boiling": everyday words, not a material from beyond what the band knows.
				static const char* Plain[] = {"stone", "stones", "rock", "rocks", "wood", "stick", "sticks", "plant", "plants", "boiling", "twisted"};
				for (const char* E : Plain)
					if (HasWord(L, E)) return -1;
				return -2; // Named, but no such material.
			};
			const int W = std::atoi(minds::JsonString(Answer, "way").c_str()) - 1;
			const int A = MaterialNamed(minds::JsonString(Answer, "material"));
			const int B = MaterialNamed(minds::JsonString(Answer, "material2"));
			const bool NeedsB = W >= 0 && W < static_cast<int>(Ws.size()) && Ws[static_cast<size_t>(W)].NeedB >= 0;
			auto Unmet = [&](int M) { return M == -2 || (M >= 0 && !((C.Met >> M) & 1u)); };
			if (Unmet(A) || (NeedsB && Unmet(B)))
			{
				++MindCounts.Unknown;
				Line += " | REFUSED: names a material the band has never met (" + minds::JsonString(Answer, "material") + ", " +
					minds::JsonString(Answer, "material2") + ")";
			}
			else if (W < 0 || W >= static_cast<int>(Ws.size()) || A < 0 || (NeedsB && B < 0))
			{
				Line += " | tries nothing";
			}
			else
			{
				const Working& K = Ws[static_cast<size_t>(W)];
				const uint32_t Id = InventionId(W, A, NeedsB ? B : -1);
				const std::string Gloss = InventionGloss(Id);
				if (K.NeedsSkill >= 0 && !Knows(C.Known, K.NeedsSkill))
				{
					++MindCounts.Dreams;
					Line += " | dreams of " + Gloss + ", which needs " + Skills[static_cast<size_t>(K.NeedsSkill)].Name + " first";
					Remember(P, "dreamed of " + Gloss + " long before anyone could make it");
				}
				else if (InventionStrength(W, A, NeedsB ? B : -1, C.Known) <= 0.0f)
				{
					++MindCounts.Failed;
					Line += " | tries " + Gloss + ": it doesn't work";
				}
				else if (HasInvention(C, Id))
				{
					Line += " | " + Gloss + ": the band already makes it";
				}
				else if (const BeliefRecord* No = Forbids(C, Id))
				{
					Shun(C, Id, P, *No);
					Line += " | " + Gloss + ": forbidden by the band's beliefs";
				}
				else
				{
					++MindCounts.Made;
					MakeFirst(C, Id, P);
					Remember(P, "thought it through and made " + Gloss + (Thought.empty() ? "" : ": \"" + Thought + "\""));
					Line += " | makes " + Gloss;
				}
			}

			// Something to work toward: a skill the band is ready for. A mind set on it finds it far
			// sooner than chance would, the quicker the less it took real people.
			std::string Aim = Lower(minds::JsonString(Answer, "work_toward"));
			if (Aim.empty()) // A thought that names something the band is ready to learn counts as setting their mind on it.
				for (size_t k = 0; k < Skills.size() && Aim.empty(); ++k)
					if (CanDiscover(C.Known, static_cast<int>(k)) && HasWord(Lower(Thought), Skills[k].Name)) Aim = Skills[k].Name;
			if (Aim.empty()) // Or what the thought worries about: the next thing on that path the band is ready to learn.
			{
				struct Topic { std::vector<const char*> Words, Path; };
				static const std::vector<Topic> Topics = {
					{{"crops", "crop", "farm", "farming", "fields", "harvest", "seeds", "grow", "soil"}, {"planting", "farming", "irrigation", "fertilizers", "genetics"}},
					{{"sick", "sickness", "heal", "healing", "medicine", "illness", "disease", "wounds", "fever"}, {"healing plants", "medicine", "vaccines", "antibiotics", "genetics", "gene editing"}},
					{{"shelter", "shelters", "homes", "houses", "hall", "walls", "village", "build"}, {"shelters", "villages", "cities", "roads"}},
					{{"war", "battle", "enemy", "enemies", "weapons", "defend", "attack", "raid"}, {"wooden spears", "spear throwers", "bows and arrows", "bronze", "iron", "gunpowder", "flight", "rockets"}},
					{{"water", "river", "thirst", "drought", "well", "wells"}, {"rafts", "irrigation", "water mills"}},
					{{"food", "hunger", "hungry", "winter", "stores", "starve"}, {"snares and traps", "drying and smoking food", "fishing", "pottery", "herding", "farming", "fertilizers"}},
					{{"teach", "learn", "knowledge", "stories", "wisdom", "elders", "remember", "read"}, {"counting", "writing", "paper", "printing", "universities"}},
					{{"trade", "goods", "merchants", "supplies", "supply", "market"}, {"money", "roads", "sailing ships", "railways"}},
					{{"tools", "tool", "craft", "make", "machines", "machine"}, {"sharp stone flakes", "hand axes", "copper working", "bronze", "iron", "the wheel", "steam engines", "factories", "engines", "electricity", "computers", "robots"}},
					{{"stars", "sky", "heavens"}, {"astronomy", "flight", "rockets", "space flight"}}};
				const std::string L = Lower(Thought);
				for (const Topic& T : Topics)
				{
					bool Speaks = false;
					for (const char* Word : T.Words) Speaks = Speaks || HasWord(L, Word);
					for (size_t k = 0; Speaks && Aim.empty() && k < T.Path.size(); ++k)
						if (const int S = SkillNamed(T.Path[k]); S >= 0 && CanDiscover(C.Known, S)) Aim = T.Path[k];
					if (!Aim.empty()) break;
				}
			}
			const int Goal = SkillMeant(Aim, C.Known);
			constexpr int kPlanting = 25;
			if (Toward.empty())
			{
				// Nothing new to learn: a thinking mind brings what its people know into use in their nation instead.
				static const int Univ = SkillNamed("universities");
				Polity* Home = C.State ? StateById(C.State) : nullptr;
				if (Home && Home->City && !Home->Universities && Has(C.Known, Univ) && Dice.Chance(0.2))
				{
					++Home->Universities;
					Line += " | nothing new to learn, so founds a university in " + StateName(*Home);
				}
				else if (Home && Home->Literacy < 0.4f && Dice.Chance(0.2))
				{
					Home->Schools = static_cast<uint16_t>(std::min(65535, Home->Schools + std::max(1, Home->Members / 100)));
					Line += " | nothing new to learn, so opens schools across " + StateName(*Home);
				}
				else Line += " | nothing left for the band to learn";
			}
			else if (Aim.empty())
			{
				Line += " | sets no goal";
			}
			else if (Goal >= 0 && Knows(C.Known, Goal))
			{
				Line += " | works toward " + Aim + ", which the band already knows";
			}
			else if (Goal < 0 || !CanDiscover(C.Known, Goal))
			{
				++MindCounts.Unknown;
				Line += " | REFUSED goal \"" + Aim + "\": not something the band is ready for";
			}
			else if (Goal == kPlanting && Eco->IceCover() > 0.15)
			{
				Line += " | works toward planting, but the seasons swing too hard in this ice age";
			}
			else if (Dice.Chance(std::min(0.25, 50.0 / std::max(50.0, static_cast<double>(Skills[static_cast<size_t>(Goal)].YearsToFind)))))
			{
				++MindCounts.Found;
				Discover(P, Goal);
				Remember(P, "set their mind on " + Aim + " and worked it out");
				Line += " | works toward " + Aim + " and FINDS it";
			}
			else
			{
				Line += " | works toward " + Aim + ", not yet";
			}
			if (!Deeds.empty()) Line += DoDeed(P, static_cast<int>(Order[t]), Lower(minds::JsonString(Answer, "deed")),
				LawMeant(minds::JsonString(Answer, "law"), minds::JsonString(Answer, "writing"), Thought), Thought);
			if (std::string Text = minds::JsonString(Answer, "writing"); Writes && Text.size() >= 10)
			{
				if (Text.size() > 600) Text.resize(600);
				std::string Kind = Lower(minds::JsonString(Answer, "kind"));
				if (Kind != "prayer" && Kind != "poem" && Kind != "story" && Kind != "law" && Kind != "record" && Kind != "philosophy") Kind = "writing";
				const Polity* Home = C.State ? StateById(C.State) : nullptr;
				Writing Piece;
				Piece.Year = Eco->Years(), Piece.Author = Name, Piece.Place = Home ? StateName(*Home) : "a band that calls its land " + LandName(C, RegionOf(C.Lat, C.Lon));
				Piece.Kind = Kind, Piece.Text = Text;
				if (Library.empty()) AddEvent(Name + " writes the first " + Kind + " anyone has written down: \"" + Text.substr(0, 160) + "\"");
				Library.push_back(Piece);
				Line += " | WRITES a " + Kind;
			}
			Log += Line + "\n";
		}
		return Log;
	}

private:
	ThoughtCounts MindCounts;
	std::mutex EventMutex;
	// Each thinker's last few thoughts, so a mind builds on them instead of starting over.
	// shortcut: not saved, so minds forget them on resume; save them if long memories matter.
	std::unordered_map<uint32_t, std::vector<std::string>> PastThoughts;
	Ecosystem* Eco;
	Rng Dice;
	uint64_t BaseSeed = 0;
	std::unique_ptr<WorkerPool> Pool;
	PeopleSettings Settings;
	std::vector<Npc> Npcs;
	std::vector<Camp> Camps;
	std::unordered_map<int, int> CampSlots; // Camp id -> index in Camps.
	std::vector<EcoEvent> Events;
	uint32_t NextId = 1;
	int NextCampId = 1;
	int HighestGeneration = 0;
	long long Births = 0;
	long long Deaths = 0;
	long long Kills = 0;
	std::array<long long, 5> Causes{};
	std::vector<bool> Regions;
	std::vector<bool> SpeciesHunted;
	int NextPopulationMark = 50;
	int NextBandMark = 2;
	int NextGenerationMark = 1;
	int NextAgeMark = 50;
	bool AnyHunt = false;
	bool AnyShare = false;
	std::array<bool, 5> AnyDeathBy{};
	int Arrivals = 0;
	// The most successful NPCs so far (most children, then longest lives), whose instincts a new band starts from.
	std::vector<std::pair<double, std::shared_ptr<const Genome>>> HallOfFame;

	std::unordered_map<uint32_t, Notable> Notables;
	std::array<std::string, 6> PlaceNames;
	int RecordBrain = kBrainHidden; // Only brains bigger than the first band's count as records.
	int NextLanguageMark = 2;
	int LanguageYear = 0;
	SkillSet KnownNow = 0;  // Skills someone alive knows.
	SkillSet EverKnown = 0; // Skills anyone has ever known.
	// The year each skill first became findable (all it builds on known somewhere); -1 not yet.
	// An older save starts the wait afresh for those already findable.
	std::vector<double> Findable;
	// Every invention ever made, keyed by InventionId: where, when and by whom it was first made.
	std::unordered_map<uint32_t, InventionRecord> InventionLog;
	// Every belief ever held; a belief's id is its place in this list plus one.
	std::vector<BeliefRecord> BeliefLog;
	int64_t Shunned = 0; // Inventions a band refused because its beliefs forbade them.
	int ReligionYear = -1;
	// Names of people with stories and of their parents, partners and children.
	std::unordered_map<uint32_t, uint16_t> KnownNames;
	uint32_t FirstLeader = 0;
	// States above the band, kept in order of id (see Polities.h and Govern).
	std::vector<Polity> States;
	uint32_t NextStateId = 1;
	int StateDays = 0;          // Days since states last took their yearly turn.
	uint8_t TiersSeen = 0;      // Bits of the tiers that have ever existed.
	int NextStateMark = 10;
	int NextCityMark = 100;
	std::vector<Battle> Battles; // The latest years of fighting, oldest first.
	std::vector<Relic> Relics;          // What cultures left behind, found or not.
	std::vector<HistoryEntry> History;  // The key moments of the world's history.
	long long WarDead = 0, Refugees = 0;
	int DeadliestBattle = 0;
	int NextWarmMark = 1;
	std::unordered_map<int64_t, double> Worn; // How worn out each farmed square's soil is, 0 .. 0.5.
	int ForestCleared = 0;                     // Forest squares cleared for fields.
	bool AnyCollapse = false;
	bool AnySchool = false, AnyLibrary = false, AnyUniversity = false;
	int NextLifeMark = 40;
	int Colonies = 0; // Bands settled across the open sea.
	bool AnyCalendar = false, AnyFestival = false, AnyMonument = false;
	int IdeasSeen = 1;
	bool AnyMission = false, AnyRevolution = false;
	bool AnySlavery = false, AnyAbolition = false;
	bool AnyScript = false;
	std::vector<uint32_t> HolyBooks; // Faiths whose teachings have been written down.
	uint8_t WaterSeen = 0; // Bits: first well, aqueduct, clean water and sewers.
	int Rumours = 0, Debunked = 0; // False stories that took hold (each a panic), and ones readers caught.
	uint8_t MediaSeen = 0; // Bits: the first newspaper, telegraph news, radio news, news on the internet, and the first rumour.
	std::unordered_map<uint32_t, std::string> Heard; // Not saved: the story going round each state this year.
	std::unordered_map<uint32_t, bool> Groups; // An experiment's people: treated or control. Not saved.
	SkillSet Ruins = 0; // What fallen states' libraries held: a later library can find and read it again.
	bool AnySecular = false;
	bool AnyMoralGods = false; // Someone has come to believe the gods judge every deed.
	bool AnyMusic = false;     // Someone has made the first instrument.
	int ArtStyles = 0; // Styles of art ever begun.
	int ArtsSeen = 0;  // Bits of ArtName kinds that have appeared.
	double TreatyYear = 0.0; // When the climate treaty was agreed, 0 not yet.
	bool AnyPark = false;
	long long Crimes = 0, CrimeDead = 0; // All crimes and killings so far.
	int JusticeSeen = 0;                 // Bits of Justice that have appeared anywhere.
	int FamilySeen = 0;                  // Bits: marriage customs (1 << M) and rights (16 << R) seen anywhere.
	int SportsSeen = 0;                  // Bits of SportName kinds played anywhere.
	int WorldGames = 0;                  // World games held so far.
	double LastGames = 0.0;              // Year of the last.
	int FaminesAll = 0;                  // Famines anywhere so far.
	double ReliefKg = 0.0;               // Food sent by one state to another's famine.
	bool AnyRelief = false, AnyGreen = false;
	int SpaceSeen = 0;          // Bits of space steps any state has made.
	bool AnySpaceRace = false;
	long long Migrants = 0; // People who moved to another state for a better life.
	bool AnyMigration = false;
	int Dynasties = 0, RoyalWeddings = 0, SuccessionWars = 0;
	int CrashesAll = 0, Hyperinflations = 0; // Market crashes and runaway prices anywhere so far.
	bool AnyExchange = false;
	long long Executions = 0;     // People put to death for crimes so far.
	int HolyWars = 0, Conversions = 0, Reformations = 0; // Wars over gods, states won by missionaries, breaks with a state faith.
	int Persecuted = 0;           // Bands made to give up their faith.
	bool AnyTolerance = false;
	bool AnyCompulsory = false;
	int FarmSeen = 0; // Bits of farming milestones reached anywhere.
	bool AnyAbolishedDeath = false;
	double WorldCourt = 0.0;      // Year the world court first sat; 0 before.
	double NextRealMark = 1e6;
	int WorldWars = 0, NuclearWars = 0;
	double WorldWarBegan = -1e9; // Not saved: after a load, a world war under way counts from then.
	double WorldWarEnded = -1e9; // shortcut: not saved, so a load right after a world war may allow the next one sooner.
	bool InWorldWar = false, AnyBomb = false, AnyWeb = false, AnyAI = false;
	double LeagueYear = 0.0;
	long long DisasterDead = 0;
	std::array<int, 5> Struck{}; // Earthquakes, tsunamis, hurricanes, floods and droughts that hit anyone or not.
	int DisastersSeen = 0;
	int GovSeen = 3; // Bits of the kinds of government that have ever existed; chieftains and monarchs are noted as tiers.
	std::vector<Writing> Library; // Everything the thinking minds have written down, oldest first.
	bool AnyVoyage = false;
	double LifeExpectancy = 0.0, BirthRate = 0.0, DeathRate = 0.0; // Not saved: counted afresh each year.
	long long DeathsThisYear = 0, BirthsAtCensus = -1;
	using AgeBands = std::array<double, 20>; // Five-year age groups, the last 95 and over.
	AgeBands WorldDead{};                     // Deaths this year by age; not saved.
	double ThirstWaterThisYear = 0.0, ThirstWaterLastYear = 0.0; // Summed best water near those who died of thirst; not saved.
	// Summed over last year's deaths of hunger (not saved): |latitude|, the camp's forage kg and stored kg per head,
	// in a state, under 5, and band size.
	std::array<double, 6> HungerThisYear{}, HungerLastYear{};
	AgeBands DeadLastYear{};                  // The same for last year, for the numbers file; not saved.
	int Protests = 0;      // Mass protests so far.
	long long Inheritances = 0; // Heirs who took up a parent's station.
	long long Divorces = 0;
	double MarriedShare = 0.0;  // Of grown people, at the last census; not saved.
	int RisesLastYear = 0; // People who rose in station last year; not saved.
	std::array<int, 5> CauseThisYear{}, CauseLastYear{}; // Deaths by cause (illness or age, predators, hunger, thirst, injury); not saved.
	std::unordered_map<uint32_t, AgeBands> StateDead; // The same by state; not saved.
	std::unordered_map<uint32_t, double> SchoolsPerHead; // Each state's schools per member at the last tally; not saved.
	// Brain recordings of the watched people (see BrainTracesJson); not saved, so they start again when a run resumes.
	struct BrainStep { double Day = 0.0; int Days = 1; std::array<float, kBrainInputs> In{}; std::vector<float> Hidden; std::array<float, kBrainActions> Chances{}; int Action = 0; float Rpe = 0.0f, Wellbeing = 0.0f; std::array<float, 5> Mods{}, Eeg{}; };
	struct BrainYear { double Year = 0.0, Age = 0.0, Learned = 0.0, Change = 0.0, MeanRpe = 0.0, Wellbeing = 0.0; int TopAction = 0; };
	struct BrainRecord { std::deque<BrainStep> Steps; std::vector<BrainYear> Life; std::vector<float> LastLearned; double RpeSum = 0.0; int RpeCount = 0; std::array<int, kBrainActions> Done{}; };
	std::array<uint32_t, 4> Watched{};
	std::unordered_map<uint32_t, BrainRecord> Traces;
	int TracedYear = -1;

	// After each day's (or step's) lessons: picks who to watch if one is missing, and records their brains.
	void RecordBrains(int Days)
	{
		if (Npcs.empty()) return;
		for (int w = 0; w < kWatched; ++w)
		{
			if (Watched[w] && Find(Watched[w])) continue;
			const Npc* Pick = nullptr;
			for (const Npc& P : Npcs)
			{
				if (std::find(Watched.begin(), Watched.end(), P.Id) != Watched.end()) continue;
				const bool Better = !Pick || (w == 0 ? P.AgeDays < Pick->AgeDays : w == 1 ? std::abs(P.AgeYears() - 30.0) < std::abs(Pick->AgeYears() - 30.0) :
					w == 2 ? P.AgeDays > Pick->AgeDays : P.BrainSize() > Pick->BrainSize());
				if (Better) Pick = &P;
			}
			if (!Pick) continue;
			if (Watched[w]) Traces.erase(Watched[w]); // Keep the dead one's record only until someone takes their place.
			Watched[w] = Pick->Id;
		}
		const int Year = static_cast<int>(Eco->Years());
		const bool NewYear = Year != TracedYear;
		TracedYear = Year;
		for (uint32_t Id : Watched)
		{
			const Npc* P = Id ? Find(Id) : nullptr;
			if (!P) continue;
			BrainRecord& R = Traces[Id];
			BrainStep S;
			S.Day = Eco->Day(), S.Days = Days, S.In = P->LastInputs, S.Hidden = P->LastHidden, S.Chances = P->LastChoice, S.Action = P->LastAction, S.Rpe = P->LastRpe, S.Wellbeing = P->Wellbeing;
			S.Mods = {P->Dopamine, P->Serotonin, P->Cortisol, P->Noradrenaline, P->Oxytocin};
			S.Eeg = EegBands(*P, P->LastHidden);
			R.Steps.push_back(std::move(S));
			if (R.Steps.size() > kTraceLength) R.Steps.pop_front();
			R.RpeSum += std::abs(P->LastRpe), ++R.RpeCount, ++R.Done[P->LastAction];
			if (!NewYear) continue;
			BrainYear Y;
			Y.Year = Eco->Years(), Y.Age = P->AgeYears(), Y.Wellbeing = P->Wellbeing, Y.MeanRpe = R.RpeSum / std::max(1, R.RpeCount);
			for (size_t k = 0; k < P->LearnedW2.size(); ++k)
			{
				Y.Learned += std::abs(P->LearnedW2[k]);
				if (k < R.LastLearned.size()) Y.Change += std::abs(P->LearnedW2[k] - R.LastLearned[k]);
			}
			Y.TopAction = static_cast<int>(std::max_element(R.Done.begin(), R.Done.end()) - R.Done.begin());
			R.Life.push_back(Y);
			R.LastLearned = P->LearnedW2, R.RpeSum = 0.0, R.RpeCount = 0, R.Done = {};
		}
	}
	bool FuelRunningOut = false;
	double FuelThisYear = 0.0; // Gt of CO2; not saved.
	int StatesFounded = 0;
	bool AnyLaw = false;
	bool AnyRoute = false, AnySeaRoute = false;
	double TradeThisYear = 0.0, WorldTrade = 0.0;
	std::vector<Disease> Diseases; // Every sickness that has ever arisen; a sickness's id is its place plus one.
	int DiseaseDays = 0;
	long long DiseaseDeaths = 0;
	bool AnyRefuge = false;
	bool AnyGrief = false;
	bool AnyStore = false;
	bool AnyToolmaker = false;
	bool OthersStarted = false;
	std::vector<double> LastReturn; // When each other kind last came back from a refuge; not saved.
	bool AnyNpcChild = false; // Not saved: a resumed run already had its first child.
	bool AnyMixedChild = false;
	uint32_t MetKinds = 0;
	std::vector<bool> EverKept; // Per species: anyone has kept a herd of it.
	uint16_t EverSown = 0;      // Crops anyone has sown.

	// Camps by one-degree square, so finding nearby camps doesn't look at every camp.
	std::unordered_map<int64_t, std::vector<int>> CampGrid;
	// People each one-degree square can feed, from its plant cover at the best time of year.
	std::vector<float> SquareCapacity;
	// Squares on the sea shore, and the people their shellfish and fish feed on top, for bands that fish.
	std::vector<uint8_t> ShoreSquare;
	std::vector<float> ShoreCapacity;
	int LandClimate = -1;
	// The latest sign in the sky everyone saw: an eclipse (the moon) or a great comet (the stars),
	// remembered for a year. Not saved.
	int OmenDays = 0, OmenSubject = 0;
	bool SawEclipse = false, SawComet = false;

	// A great comet comes about every 20 years, and a total eclipse crosses some band's land
	// about every 50 (a band's own sky sees one only every few centuries).
	void WatchSky(int Days)
	{
		OmenDays = std::max(0, OmenDays - Days);
		// shortcut: separate dice from the people's, so the rest of the run is unchanged by the sky.
		Rng Sky(static_cast<uint64_t>(Eco->Day()) * 0x94D049BB133111EBull ^ 0x5EEDull);
		const double PerDay = Days / Ecosystem::kDaysPerYear;
		if (Sky.Chance(PerDay / 50.0))
		{
			OmenDays = 365, OmenSubject = kMoonSubject;
			if (!SawEclipse) AddEvent("The sun goes dark at midday as the moon passes over it: the first eclipse anyone wonders at");
			SawEclipse = true;
		}
		else if (Sky.Chance(PerDay / 20.0))
		{
			OmenDays = 365, OmenSubject = kStarsSubject;
			if (!SawComet) AddEvent("A great comet hangs in the night sky for weeks: the first anyone wonders at");
			SawComet = true;
		}
	}

	int SeenBlast = -1; // Eco->LastBlast().Count already dealt with; not saved, so a reload skips old blasts.

	// Everyone near an eruption or an impact dies in the blast.
	void SurviveBlast()
	{
		const auto& B = Eco->LastBlast();
		if (SeenBlast >= 0 && B.Count != SeenBlast)
			for (Npc& P : Npcs)
				if (P.Alive && DistanceKm(P.Lat, P.Lon, B.Lat, B.Lon) < B.RadiusKm) Die(P, 4);
		SeenBlast = B.Count;
	}

	// Gatherable plant food people have used up, per quarter-degree square.
	std::unordered_map<int64_t, double> Gathered;

	static constexpr double kPi = 3.14159265358979323846;
	static constexpr double kKmPerDegree = 111.0;

	// ---- Helpers ----------------------------------------------------------------------------

	static std::string Num(double V)
	{
		char Buf[32];
		std::snprintf(Buf, sizeof(Buf), "%.4g", V);
		return Buf;
	}

	static std::string Matrix(const float* Data, int RowCount, int ColCount)
	{
		std::string J = "[";
		for (int r = 0; r < RowCount; ++r)
		{
			if (RowCount > 1) J += r ? ",[" : "[";
			for (int c = 0; c < ColCount; ++c)
			{
				J += (c ? "," : "") + Num(Data[r * ColCount + c]);
			}
			if (RowCount > 1) J += "]";
		}
		return J + "]";
	}

	void AddEvent(const std::string& Text)
	{
		Events.push_back({Eco->Years(), Text});
		if (Text.find("first") != std::string::npos || Text.find("First") != std::string::npos) AddHistory(HistoryEntry::GreatEvent, 2.5f, Text);
	}
	// A key moment for the history book. Each thousand years keeps its 20 weightiest; the book shows 10.
	void AddHistory(uint8_t Kind, float Weight, std::string Text)
	{
		if (Text.empty()) return;
		Text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(Text[0])));
		const double Year = Eco->Years();
		History.push_back({Year, Kind, Weight, Text});
		const long long Era = static_cast<long long>(std::floor(Year / 1000.0));
		int InEra = 0;
		size_t Least = History.size();
		for (size_t i = History.size(); i-- > 0 && static_cast<long long>(std::floor(History[i].Year / 1000.0)) == Era;)
		{
			++InEra;
			if (Least == History.size() || History[i].Weight < History[Least].Weight) Least = i;
		}
		if (InEra > 20) History.erase(History.begin() + static_cast<std::ptrdiff_t>(Least));
	}

	// Chance of something with daily chance P happening at least once in Days days.
	static double OverDays(double P, int Days)
	{
		if (Days == 1)
		{
			return P;
		}
		const double X = P * Days;
		// For rare things the first terms are exact enough, and much cheaper than pow().
		return X < 0.05 ? X - 0.5 * X * X * (1.0 - 1.0 / Days) : 1.0 - std::pow(1.0 - P, Days);
	}

	// False if everyone is gone and no new band comes.
	bool RestartIfGone()
	{
		if (Settings.OtherHumans && !OthersStarted && !Npcs.empty()) StartOthers();
		else if (OthersStarted) BringBackOthers();
		if (std::any_of(Npcs.begin(), Npcs.end(), [](const Npc& P) { return P.Kind == 0; }))
		{
			return true;
		}
		if (!Settings.NewBandWhenGone)
		{
			return !Npcs.empty();
		}
		StartBand();
		AddEvent("A new band of " + std::to_string(Settings.StartCount) + " arrives in East Africa, born with the instincts of the most successful of those before (band " +
			std::to_string(Arrivals) + ")");
		return true;
	}

	static int64_t KeyOf(double Lat, double Lon)
	{
		const int64_t R = static_cast<int64_t>(std::floor((Lat + 90.0) * 4.0));
		int64_t C = static_cast<int64_t>(std::floor((Lon + 180.0) * 4.0));
		C = ((C % 1440) + 1440) % 1440;
		return R * 1440 + C;
	}

	static double DistanceKm(double LatA, double LonA, double LatB, double LonB)
	{
		const double DLat = (LatB - LatA) * kKmPerDegree;
		double DLon = LonB - LonA;
		if (DLon > 180.0) DLon -= 360.0;
		if (DLon < -180.0) DLon += 360.0;
		DLon *= kKmPerDegree * std::cos((LatA + LatB) * 0.5 * kPi / 180.0);
		return std::sqrt(DLat * DLat + DLon * DLon);
	}

	// The point Km away from (Lat, Lon) in direction Angle (0 = east, pi/2 = north).
	static void Offset(double Lat, double Lon, double Angle, double Km, double& OutLat, double& OutLon)
	{
		const double CosLat = std::max(0.1, std::cos(Lat * kPi / 180.0));
		OutLat = Lat + std::sin(Angle) * Km / kKmPerDegree;
		OutLon = Lon + std::cos(Angle) * Km / (kKmPerDegree * CosLat);
		if (OutLon > 180.0) OutLon -= 360.0;
		if (OutLon < -180.0) OutLon += 360.0;
	}

	bool Livable(double Lat, double Lon, bool Fisher = false) const
	{
		// Deep desert with no river or spring is no place to live, only to cross in a wet spell,
		// except on the shore for a band that knows its springs.
		return Lat < 80.0 && Lat > -60.0 && Eco->IsLand(Lat, Lon) && Eco->AltitudeAt(Lat, Lon) < 4000.0 &&
			(Eco->WaterAt(Lat, Lon) >= 0.1 || (Fisher && ShoreFood(Lat, Lon) > 0.0));
	}

	// How much room a kind's land gives it. In the 5,000 years before another kind's real end date
	// its land runs short, so it dies out close to when the real ones did.
	// shortcut: a timed decline, not competition or climate; replace if those are ever modelled well enough to do it.
	float NumbersNow(uint8_t Kind) const
	{
		const HomininKind& K = OtherKinds()[Kind];
		if (Kind == 0) return K.Numbers;
		const double Past = K.LastYearsAgo + 5000.0 - Eco->YearsAgo();
		return K.Numbers * static_cast<float>(std::clamp(1.0 - Past / 5000.0, 0.0, 1.0));
	}

	// Livable, and within where the band's kind of human could live.
	bool LivableFor(uint8_t Kind, double Lat, double Lon, bool Fisher = false) const
	{
		const std::vector<RangeBox>& R = OtherKinds()[Kind].Range;
		bool In = R.empty();
		for (const RangeBox& B : R) In = In || B.Contains(Lat, Lon);
		return In && Livable(Lat, Lon, Fisher);
	}

	// Runs Body(i) for i in [0, N) on all cores when the pool is up (Step), else in turn (StepDay).
	void InParallel(size_t N, const std::function<void(size_t)>& Body)
	{
		if (Pool) Pool->For(N, Body);
		else
			for (size_t i = 0; i < N; ++i) Body(i);
	}

	int CampSlot(int Id) const
	{
		auto It = CampSlots.find(Id);
		return It == CampSlots.end() ? 0 : It->second;
	}

	// ---- Inborn wiring ----------------------------------------------------------------------

	// The starting instincts: eat when hungry, drink when thirsty, rest when tired, hide from
	// danger, seek company, and a weak urge to chase game. Nothing about where things are, how
	// to hunt well, sharing or exploring: that has to be learned or evolved.
	static Genome InstinctGenome()
	{
		Genome G;
		// Each of the 12 hidden neurons starts out mostly watching one input.
		for (int h = 0; h < kBrainHidden; ++h)
		{
			G.W1[h * kBrainInputs + h] = 3.0f;
			G.B1[h] = -1.5f;
			G.Region[static_cast<size_t>(h)] = static_cast<uint8_t>(kInputRegion[h]);
		}
		auto Link = [&G](int Hidden, Action A, float W) { G.W2[Hidden * kBrainActions + static_cast<int>(A)] = W; };
		Link(0, Action::Forage, 1.5f);
		Link(1, Action::Drink, 3.0f);
		Link(2, Action::Rest, 1.5f);
		Link(3, Action::Hide, 2.0f);
		Link(4, Action::Socialize, 1.0f);
		Link(7, Action::Hunt, 0.8f); // Early humans already chased game; how well is up to them.
		G.B2[static_cast<int>(Action::Forage)] = 0.5f;
		G.B2[static_cast<int>(Action::Hunt)] = -0.5f;
		G.B2[static_cast<int>(Action::ShareFood)] = -1.0f;
		G.B2[static_cast<int>(Action::Explore)] = -0.5f;
		for (Action A : {Action::Teach, Action::Trade, Action::Fight}) G.B2[static_cast<int>(A)] = -1.5f; // Faint urges, to be learned or evolved.
		return G;
	}

	Genome Mutate(const Genome& From, float Amount)
	{
		Genome G = From;
		auto Nudge = [&](float& W)
		{
			if (Dice.Chance(0.1))
			{
				W += static_cast<float>(Dice.Gaussian()) * Amount;
			}
		};
		for (float& W : G.W1) Nudge(W);
		for (float& W : G.B1) Nudge(W);
		for (float& W : G.W2) Nudge(W);
		for (float& W : G.B2) Nudge(W);
		// Now and then a child is born with a neuron more, or one fewer.
		if (Dice.Chance(0.02))
		{
			G.AddNeuron(Dice);
		}
		else if (G.Hidden() > 4 && Dice.Chance(0.01))
		{
			G.RemoveNeuron(static_cast<int>(Dice.Next() % static_cast<uint64_t>(G.Hidden())));
		}
		// Learning, curiosity and copying never quite die out: every human brain keeps some plasticity.
		G.LearningRate = std::clamp(G.LearningRate * static_cast<float>(std::exp(Dice.Gaussian() * 0.1)), 0.02f, 0.5f);
		G.Curiosity = std::clamp(G.Curiosity * static_cast<float>(std::exp(Dice.Gaussian() * 0.1)), 0.2f, 2.0f);
		G.Imitation = std::clamp(G.Imitation * static_cast<float>(std::exp(Dice.Gaussian() * 0.1)), 0.03f, 0.5f);
		G.Mask();
		G.Kindness = std::clamp(G.Kindness + static_cast<float>(Dice.Gaussian() * 0.05), 0.05f, 0.95f);
		return G;
	}

	// The child's brain is as big as one parent's; each weight comes from one parent or the
	// other where both have that neuron, then a few mutate.
	Genome Cross(const Genome& Mum, const Genome& Dad)
	{
		const bool LikeMum = Dice.Chance(0.5);
		Genome G = LikeMum ? Mum : Dad;
		const Genome& Rest = LikeMum ? Dad : Mum;
		const size_t Shared = static_cast<size_t>(std::min(G.Hidden(), Rest.Hidden()));
		for (size_t k = 0; k < Shared * kBrainInputs; ++k) if (Dice.Chance(0.5)) G.W1[k] = Rest.W1[k];
		for (size_t k = 0; k < Shared; ++k) if (Dice.Chance(0.5)) G.B1[k] = Rest.B1[k];
		for (size_t k = 0; k < Shared * kBrainActions; ++k) if (Dice.Chance(0.5)) G.W2[k] = Rest.W2[k];
		for (size_t k = 0; k < G.B2.size(); ++k) if (Dice.Chance(0.5)) G.B2[k] = Rest.B2[k];
		if (Dice.Chance(0.5)) G.LearningRate = Rest.LearningRate;
		if (Dice.Chance(0.5)) G.Curiosity = Rest.Curiosity;
		if (Dice.Chance(0.5)) G.Imitation = Rest.Imitation;
		if (Dice.Chance(0.5)) G.Kindness = Rest.Kindness;
		return Mutate(G, 0.15f);
	}

	// ---- Places -----------------------------------------------------------------------------

	void RegrowGatherable(int Days = 1)
	{
		const double Left = Days == 1 ? 0.97 : std::pow(0.97, Days);
		for (auto It = Gathered.begin(); It != Gathered.end();)
		{
			It->second *= Left;
			It = It->second < 1.0 ? Gathered.erase(It) : std::next(It);
		}
	}

	// Plant food left at a spot, plus shellfish and fish on a shore for a band that fishes.
	double GatherableAt(double Lat, double Lon, bool Shore = false) const
	{
		double Full = (Eco->PlantCover(Lat, Lon) + (Shore ? ShoreFood(Lat, Lon) : 0.0)) * Settings.GatherableKg;
		if (auto W = Worn.find(KeyOf(Lat, Lon)); W != Worn.end()) Full *= 1.0 - W->second;
		auto It = Gathered.find(KeyOf(Lat, Lon));
		return std::max(0.0, Full - (It == Gathered.end() ? 0.0 : It->second));
	}

	// The shore counts as this much plant cover (shellfish and fish were the food that let people live along dry coasts).
	// shortcut: a whole one-degree square counts as shore if any part of it is sea; use a finer coast mask if coasts matter more.
	static constexpr double kShoreCover = 0.3;
	static constexpr int kFishing = 17;
	double ShoreFood(double Lat, double Lon) const
	{
		if (ShoreSquare.empty()) return 0.0;
		// The lowest tides, at new and full moon, bare the most shellfish.
		const double Tide = 1.0 + 0.15 * std::cos(2.0 * sky::kTau * sky::MoonAge(Eco->Day()) / sky::kLunarMonth);
		return ShoreSquare[static_cast<size_t>(GridKey(std::clamp(GridRow(Lat), 0, 179), GridCol(Lon)))] ? kShoreCover * Tide : 0.0;
	}
	static bool Fishes(const Camp& C) { return Knows(C.Known, kFishing); }
	// Bands that live off the sea also know its shore springs, where fresh groundwater seeps out even on desert coasts.
	// shortcut: every shore square has springs for a fishing band; use real spring sites if coasts need to be finer.
	static constexpr double kShoreWater = 0.5;
	double WaterFor(const Camp& C, double Lat, double Lon) const
	{
		double W = Eco->WaterAt(Lat, Lon);
		if (Fishes(C) && ShoreFood(Lat, Lon) > 0.0) W = std::max(W, kShoreWater);
		if (const Polity* S = C.State ? StateById(C.State) : nullptr; S && S->Capital == C.Id && Aqueducts(*S)) W = std::max(W, 0.8);
		return W;
	}

	static int64_t GridKey(int Row, int Col) { return static_cast<int64_t>(Row) * 360 + ((Col % 360) + 360) % 360; }
	static int GridRow(double Lat) { return static_cast<int>(std::floor(Lat + 90.0)); }
	static int GridCol(double Lon) { return static_cast<int>(std::floor(Lon + 180.0)); }

	void GridAdd(int Slot)
	{
		CampGrid[GridKey(GridRow(Camps[Slot].Lat), GridCol(Camps[Slot].Lon))].push_back(Slot);
	}

	void GridRemove(int Slot)
	{
		std::vector<int>& List = CampGrid[GridKey(GridRow(Camps[Slot].Lat), GridCol(Camps[Slot].Lon))];
		List.erase(std::remove(List.begin(), List.end(), Slot), List.end());
	}

	// Other camps within Km of a point, not counting camp SelfId.
	// Counts other camps within Km, stopping once Limit are found.
	int CampsNear(double Lat, double Lon, double Km, int SelfId, int Limit = 1 << 30) const
	{
		const int Rows = static_cast<int>(std::ceil(Km / kKmPerDegree));
		const int Cols = std::min(180, static_cast<int>(std::ceil(Km / (kKmPerDegree * std::max(0.05, std::cos(Lat * kPi / 180.0))))));
		const int R0 = GridRow(Lat);
		const int C0 = GridCol(Lon);
		int Count = 0;
		for (int r = R0 - Rows; r <= R0 + Rows; ++r)
		{
			for (int c = C0 - Cols; c <= C0 + Cols; ++c)
			{
				auto It = CampGrid.find(GridKey(r, c));
				if (It == CampGrid.end())
				{
					continue;
				}
				for (int Slot : It->second)
				{
					const Camp& C = Camps[Slot];
					Count += C.Id != SelfId && DistanceKm(Lat, Lon, C.Lat, C.Lon) < Km;
					if (Count >= Limit) return Count;
				}
			}
		}
		return Count;
	}

	void MeasureLand()
	{
		SquareCapacity.assign(180 * 360, 0.0f);
		ShoreSquare.assign(180 * 360, 0);
		ShoreCapacity.assign(180 * 360, 0.0f);
		for (int r = 0; r < 180; ++r)
		{
			for (int c = 0; c < 360; ++c)
			{
				double Cover = 0.0;
				int Lands = 0;
				int Shores = 0; // Land a fishing band can live on, desert shore included.
				int Seas = 0;
				for (int k = 0; k < 16; ++k)
				{
					const double Lat = r - 90.0 + (k / 4 + 0.5) / 4.0;
					const double Lon = c - 180.0 + (k % 4 + 0.5) / 4.0;
					const bool Ok = Livable(Lat, Lon);
					Cover += Ok ? Eco->BestCover(Lat, Lon) / 16.0 : 0.0;
					Lands += Ok;
					Shores += Ok || (Eco->IsLand(Lat, Lon) && Eco->AltitudeAt(Lat, Lon) < 4000.0 && Lat < 80.0 && Lat > -60.0);
					Seas += !Eco->IsLand(Lat, Lon);
				}
				const double AreaKm2 = kKmPerDegree * kKmPerDegree * std::cos((r - 89.5) * kPi / 180.0);
				const size_t Sq = static_cast<size_t>(r) * 360 + c;
				SquareCapacity[Sq] = static_cast<float>(Cover * AreaKm2 * Settings.PeoplePerKm2);
				ShoreSquare[Sq] = Shores > 0 && Seas > 0;
				// Shellfish beds and fish feed far more people per km of coast than the land behind it does, as
				// many as the best grassland over the whole square, which lets a band string out along a dry shore.
				ShoreCapacity[Sq] = ShoreSquare[Sq] ? static_cast<float>(AreaKm2 * Settings.PeoplePerKm2) : 0.0f;
			}
		}
	}

	// How much of what the land around a camp can feed is still free: its own square and two rings around it.
	void MeasureRoom()
	{
		static const int SpearThrowers = SkillNamed("spear throwers");
		// Ice ages change how much land there is and how much it grows.
		if (SquareCapacity.empty() || LandClimate != Eco->ClimateVersion())
		{
			LandClimate = Eco->ClimateVersion();
			MeasureLand();
		}
		InParallel(Camps.size(), [&](size_t Here)
		{
			Camp& C = Camps[Here];
			const int R0 = GridRow(C.Lat);
			const int C0 = GridCol(C.Lon);
			double Capacity = 0.0;
			double Living = 0.0;
			const bool Outmatched = C.Kind == 0 && !Has(C.Known, SpearThrowers);
			for (int r = std::max(0, R0 - 2); r <= std::min(179, R0 + 2); ++r)
			{
				for (int c = C0 - 2; c <= C0 + 2; ++c)
				{
					const int Col = ((c % 360) + 360) % 360;
					Capacity += SquareCapacity[static_cast<size_t>(r) * 360 + Col] + (Fishes(C) ? ShoreCapacity[static_cast<size_t>(r) * 360 + Col] : 0.0f);
					auto It = CampGrid.find(GridKey(r, Col));
					if (It != CampGrid.end())
					{
						for (int Slot : It->second)
						{
							// Other humans hold their lands against NPCs who don't yet hunt from afar with spear throwers,
							// as the Neanderthals of the Levant held back the first who left Africa.
							Living += static_cast<double>(Camps[Slot].Members.size()) * (Outmatched && Camps[Slot].Kind != 0 ? 3.0 : 1.0);
						}
					}
				}
			}
			Capacity *= C.Effects.Land * NumbersNow(C.Kind);
			C.Room = Capacity > 0.0 ? static_cast<float>(std::clamp(1.0 - Living / Capacity, 0.0, 1.0)) : 0.0f;
		});
	}

	// Reads what each camp can see and knows today.
	void SenseCamps(int Days)
	{
		// Each camp only writes its own fields here, so camps are worked out on all cores.
		InParallel(Camps.size(), [&](size_t Here)
		{
			Camp& C = Camps[Here];
			C.Known = 0;
			for (int i : C.Members)
			{
				C.Known |= Npcs[i].Skills;
			}
			// Industrial know-how works only where the band's state can build with it.
			const Polity* Mine = C.State ? StateById(C.State) : nullptr;
			const SkillSet Usable = C.Known & ~(IndustrialSkills() & ~(Mine ? Mine->Known : SkillSet(0)));
			C.Effects = EffectsOf(Usable);
			AddInventionEffects(C.Inventions, Usable, C.Effects);
			AddBeliefEffects(C);
		});
		WeighReputations();
		RememberPlaces(Days);
		InParallel(Camps.size(), [&](size_t Here)
		{
			Camp& C = Camps[Here];
			C.Nearby = 0;
			C.Neighbour = 0;
			C.SeenStrangers = 0.0f;
			for (int r = GridRow(C.Lat) - 1; r <= GridRow(C.Lat) + 1; ++r)
			{
				for (int c = GridCol(C.Lon) - 1; c <= GridCol(C.Lon) + 1; ++c)
				{
					auto It = CampGrid.find(GridKey(r, c));
					if (It == CampGrid.end()) continue;
					for (int Slot : It->second)
					{
						const Camp& O = Camps[Slot];
						if (O.Id == C.Id || DistanceKm(C.Lat, C.Lon, O.Lat, O.Lon) >= 100.0) continue;
						C.Neighbour = O.Id;
						C.SeenStrangers = std::min(1.0f, C.SeenStrangers + 1.0f / 3.0f);
						if (Understand(C, O)) C.Nearby |= O.Known;
					}
				}
			}
			// What anyone in its state knows travels along its roads and through its rulers.
			if (const Polity* S = C.State ? StateById(C.State) : nullptr) C.Nearby |= S->Known | S->Heard;
		});
		MeasureRoom();
		InParallel(Camps.size(), [&](size_t Here)
		{
			Camp& C = Camps[Here];
			C.SeenDanger = static_cast<float>(std::clamp(Eco->PredatorsNear(C.Lat, C.Lon) / 40.0, 0.0, 1.0));
			C.SeenFood = static_cast<float>(std::clamp(GatherableAt(C.Lat, C.Lon, Fishes(C)) / Settings.GatherableKg, 0.0, 1.0));
			C.SeenGame = static_cast<float>(std::clamp(Eco->GameNear(C.Lat, C.Lon, 1000.0) / 2000.0, 0.0, 1.0));
			C.SeenWater = static_cast<float>(WaterFor(C, C.Lat, C.Lon));
			C.SeenSeason = static_cast<float>(Eco->GrowingSeason(C.Lat));
		});
	}

	// How good a place looks for camp SelfId: food to gather, water and game, minus danger and
	// minus other camps already there (bands keep their own range, so they spread out).
	double PlaceScore(double Lat, double Lon, const Camp& Self) const
	{
		const int SelfId = Self.Id;
		if (!Livable(Lat, Lon, Fishes(Self)))
		{
			return -1.0;
		}
		const double Crowd = 0.1 * CampsNear(Lat, Lon, 50.0, SelfId, 4);
		const double Food = GatherableAt(Lat, Lon, Fishes(Self)) / Settings.GatherableKg;
		const double Water = WaterFor(Self, Lat, Lon);
		const double Game = std::clamp(Eco->GameNear(Lat, Lon, 1000.0) / 2000.0, 0.0, 1.0);
		const double Danger = std::clamp(Eco->PredatorsNear(Lat, Lon) / 40.0, 0.0, 1.0);
		// Too far from water to keep up by walking to it (see LiveThroughDays): no amount of food makes up for that.
		return 0.5 * Food + 0.3 * std::min(Water, 0.6) + 0.2 * Game - 0.1 * Danger - Crowd - (Water < 0.34 ? 0.3 : 0.0);
	}

	// ---- Camps ------------------------------------------------------------------------------

	// Rebuilds each camp's member list, drops empty camps and refreshes everyone's band size.
	void IndexCamps()
	{
		CampSlots.clear();
		for (size_t c = 0; c < Camps.size(); ++c)
		{
			Camps[c].Members.clear();
			CampSlots[Camps[c].Id] = static_cast<int>(c);
		}
		for (size_t i = 0; i < Npcs.size(); ++i)
		{
			Camps[CampSlot(Npcs[i].Camp)].Members.push_back(static_cast<int>(i));
		}
		Camps.erase(std::remove_if(Camps.begin(), Camps.end(), [](const Camp& C) { return C.Members.empty(); }), Camps.end());
		CampSlots.clear();
		CampGrid.clear();
		for (size_t c = 0; c < Camps.size(); ++c)
		{
			CampSlots[Camps[c].Id] = static_cast<int>(c);
			GridAdd(static_cast<int>(c));
			for (int i : Camps[c].Members)
			{
				Npcs[i].BandSize = static_cast<int>(Camps[c].Members.size());
			}
		}
	}

	// A camp stays while food and water hold out, then heads for the best place its scouts
	// have found, or failing that the best-looking place within a day's walk.
	void MoveCamps(int Days = 1)
	{
		// Each band weighs where to go on all cores, seeing where everyone was at the start, with its
		// own dice; then they move in turn.
		struct Plan
		{
			bool Go = false;
			double Lat = 0.0, Lon = 0.0;
			const Npc* Elder = nullptr;
		};
		std::vector<Plan> Plans(Camps.size());
		const uint64_t Today = static_cast<uint64_t>(Eco->Day());
		InParallel(Camps.size(), [&](size_t Slot)
		{
			Camp& C = Camps[Slot];
			Rng Mine(BaseSeed ^ (Today * 0xD6E8FEB86659FD93ull) ^ (static_cast<uint64_t>(C.Id) * 0x9E3779B97F4A7C15ull));
			C.ScoutScore *= Days == 1 ? 0.995 : std::pow(0.995, Days); // Old news gets less trustworthy.
			C.DaysHere += Days;
			const double Here = PlaceScore(C.Lat, C.Lon, C);
			const double Food = GatherableAt(C.Lat, C.Lon, Fishes(C)) / std::max(1.0, (Eco->PlantCover(C.Lat, C.Lon) + (Fishes(C) ? ShoreFood(C.Lat, C.Lon) : 0.0)) * Settings.GatherableKg);
			const bool Crowded = C.DaysHere > 30 && CampsNear(C.Lat, C.Lon, 30.0, C.Id, 1) > 0;
			// Water trips take more than 60% of the day below 0.34 of the best water nearby, and people start dying of thirst.
			const bool Stressed = Food < 0.4 || WaterFor(C, C.Lat, C.Lon) < 0.2 || C.BestWater < 0.34f || Crowded || (C.DaysHere > 90 && Mine.Chance(OverDays(0.02, Days)));
			if (!Stressed)
			{
				return;
			}
			double TargetLat = C.Lat;
			double TargetLon = C.Lon;
			const Npc* Elder = nullptr;
			if (WaterFor(C, C.Lat, C.Lon) < 0.3 || Food < 0.4)
			{
				// In hard times the band asks its oldest: where was there water before?
				for (int i : C.Members)
				{
					const Npc& P = Npcs[static_cast<size_t>(i)];
					if (P.RefugeWater > 0.0f && P.AgeYears() >= 25.0 && (!Elder || P.AgeDays > Elder->AgeDays)) Elder = &P;
				}
				if (Elder && (DistanceKm(C.Lat, C.Lon, Elder->RefugeLat, Elder->RefugeLon) > 1500.0 ||
					PlaceScore(Elder->RefugeLat, Elder->RefugeLon, C) < Here + 0.05)) Elder = nullptr;
			}
			if (Elder)
			{
				TargetLat = Elder->RefugeLat;
				TargetLon = Elder->RefugeLon;
			}
			else if (C.ScoutScore > Here + 0.05)
			{
				TargetLat = C.ScoutLat;
				TargetLon = C.ScoutLon;
			}
			else
			{
				double Best = Here;
				for (int d = 0; d < 8; ++d)
				{
					double La = 0.0;
					double Lo = 0.0;
					Offset(C.Lat, C.Lon, (d + Mine.Uniform()) * kPi / 4.0, 25.0, La, Lo);
					const double S = PlaceScore(La, Lo, C);
					if (S > Best)
					{
						Best = S;
						TargetLat = La;
						TargetLon = Lo;
					}
				}
			}
			Plans[Slot] = {true, TargetLat, TargetLon, Elder};
		});
		for (size_t Slot = 0; Slot < Camps.size(); ++Slot)
		{
			if (!Plans[Slot].Go) continue;
			Camp& C = Camps[Slot];
			const double TargetLat = Plans[Slot].Lat, TargetLon = Plans[Slot].Lon;
			if (const Npc* Elder = Plans[Slot].Elder; Elder && !AnyRefuge)
			{
				AnyRefuge = true;
				AddEvent(PersonName(Elder->Name) + ", aged " + std::to_string(static_cast<int>(Elder->AgeYears())) +
					", leads their band in a hard time to a place they remember from years before");
				Remember(*Elder, "led their band in a hard time to a well-watered place they remembered from years before" +
					Say(C, NameWord(*Elder), {C.Words[7], "come"}, {C.Words[0], "water"}));
			}
			const double Km = DistanceKm(C.Lat, C.Lon, TargetLat, TargetLon);
			if (Km < 1.0)
			{
				continue;
			}
			const double Step = std::min(1.0, 25.0 * Days / Km); // A day's walk per day.
			double DLon = TargetLon - C.Lon;
			if (DLon > 180.0) DLon -= 360.0;
			if (DLon < -180.0) DLon += 360.0;
			const double NewLat = C.Lat + (TargetLat - C.Lat) * Step;
			double NewLon = C.Lon + DLon * Step;
			if (NewLon > 180.0) NewLon -= 360.0;
			if (NewLon < -180.0) NewLon += 360.0;
			if (LivableFor(C.Kind, NewLat, NewLon, Fishes(C)))
			{
				GridRemove(static_cast<int>(Slot));
				C.Lat = NewLat;
				C.Lon = NewLon;
				GridAdd(static_cast<int>(Slot));
				C.DaysHere = 0;
				if (Step >= 1.0)
				{
					C.ScoutScore = -1.0; // Arrived.
				}
			}
			else
			{
				C.ScoutScore = -1.0; // Can't get there from here.
			}
		}
	}

	void SplitAndMergeCamps(int Days = 1)
	{
		const size_t Existing = Camps.size();
		for (size_t c = 0; c < Existing; ++c)
		{
			// Big camps split, and so do smaller ones once the land around can't feed more; then the
			// ones who leave go far, looking for land of their own.
			const int Size = static_cast<int>(Camps[c].Members.size());
			// Crowded bands split from 30: real foraging bands rarely fall below about 25, and smaller ones
			// keep losing what they know when the few who knew it die.
			const bool Full = Size >= 30 && Camps[c].Room < 0.2f;
			// Bands held together by shared beliefs grow bigger before they split.
			const int SplitAt = static_cast<int>(Settings.SplitSize * (1.0f + 0.5f * Camps[c].Cohesion));
			if ((Size < SplitAt && !Full) || !Dice.Chance(OverDays(0.01, Days)))
			{
				continue;
			}
			// About half leave, families together: children go where their mothers go.
			Camp New;
			New.Id = NextCampId++;
			New.Words = Camps[c].Words;
			New.Kind = Camps[c].Kind;
			New.Met = Camps[c].Met;
			New.Inventions = Camps[c].Inventions;
			New.Lexicon = Camps[c].Lexicon;
			// The ones who leave don't always carry every belief with them.
			for (uint32_t F : Camps[c].Faith) if (Dice.Chance(0.85)) New.Faith.push_back(F);
			New.State = Camps[c].State; // A daughter band stays in its state.
			New.Exposed = Camps[c].Exposed;
			New.Cohesion = Camps[c].Cohesion;
			MaybeSchism(New);
			double Angle = Dice.Range(0.0, 2.0 * kPi);
			if (Camps[c].ScoutScore > 0.0)
			{
				Angle = std::atan2(Camps[c].ScoutLat - Camps[c].Lat, Camps[c].ScoutLon - Camps[c].Lon);
			}
			bool Placed = false;
			// Shore bands with rafts or boats sometimes paddle out to land they can see or guess at, as the first to reach Australia did.
			// They make for the emptiest land they find. Only foragers do this; farmers settle near their fields.
			const bool Paddle = !Full && !Camps[c].State && !Knows(Camps[c].Known, 25) && Camps[c].Effects.Travel > 1.0f && Fishes(Camps[c]) && ShoreFood(Camps[c].Lat, Camps[c].Lon) > 0.0 && Dice.Chance(0.2);
			double Fewest = 1e18;
			for (int Try = 0; Try < 8 && (Paddle || !Placed); ++Try)
			{
				const double Far = Full || Paddle ? Dice.Range(60.0, 150.0) * Camps[c].Effects.Travel : Dice.Range(30.0, 60.0);
				double La = 0.0, Lo = 0.0;
				Offset(Camps[c].Lat, Camps[c].Lon, Angle + Try * 0.8, Far, La, Lo);
				if (!LivableFor(New.Kind, La, Lo, Fishes(Camps[c]))) continue;
				const double Near = Paddle ? static_cast<double>(CampSlotsNear(La, Lo, 100.0).size()) - Far / 1000.0 : 0.0; // Emptiest, then farthest.
				if (Near < Fewest) Fewest = Near, New.Lat = La, New.Lon = Lo, Placed = true;
			}
			if (!Placed)
			{
				continue;
			}
			std::unordered_map<uint32_t, bool> Leaving;
			for (int i : Camps[c].Members)
			{
				if (!Npcs[i].IsChild())
				{
					Leaving[Npcs[i].Id] = Dice.Chance(0.5);
				}
			}
			for (int i : Camps[c].Members)
			{
				Npc& P = Npcs[i];
				auto It = Leaving.find(P.IsChild() ? P.Mother : P.Id);
				if (It != Leaving.end() && It->second)
				{
					P.Camp = New.Id;
				}
			}
			Camps.push_back(New);
		}
		IndexCamps();

		// Small camps that run into each other join up.
		bool Merged = false;
		std::vector<int> Near;
		for (size_t a = 0; a < Camps.size(); ++a)
		{
			// Only camps in the same or a neighbouring one-degree square can be within 15 km.
			Near.clear();
			if (Camps[a].Members.empty() || Camps[a].Members.size() >= static_cast<size_t>(Settings.SplitSize) * 3 / 4)
			{
				continue;
			}
			for (int r = GridRow(Camps[a].Lat) - 1; r <= GridRow(Camps[a].Lat) + 1; ++r)
			{
				for (int c = GridCol(Camps[a].Lon) - 1; c <= GridCol(Camps[a].Lon) + 1; ++c)
				{
					auto It = CampGrid.find(GridKey(r, c));
					if (It != CampGrid.end())
					{
						for (int Slot : It->second)
						{
							if (Slot > static_cast<int>(a))
							{
								Near.push_back(Slot);
							}
						}
					}
				}
			}
			std::sort(Near.begin(), Near.end());
			for (int Slot : Near)
			{
				const size_t b = static_cast<size_t>(Slot);
				const size_t Together = Camps[a].Members.size() + Camps[b].Members.size();
				if (Camps[a].Members.empty() || Camps[b].Members.empty() || Together > static_cast<size_t>(Settings.SplitSize) * 3 / 4 ||
					DistanceKm(Camps[a].Lat, Camps[a].Lon, Camps[b].Lat, Camps[b].Lon) > 15.0)
				{
					continue;
				}
				// Bands of different kinds of human mostly keep apart; now and then they join.
				if (Camps[a].Kind != Camps[b].Kind)
				{
					NoteMeeting(Camps[a], Camps[b]);
					if (!Dice.Chance(0.05)) continue;
				}
				for (int i : Camps[b].Members)
				{
					Npcs[i].Camp = Camps[a].Id;
					Camps[a].Members.push_back(i);
				}
				Camps[b].Members.clear();
				Camps[a].Met |= Camps[b].Met;
				for (uint32_t Id : Camps[b].Inventions) TakeUp(Camps[a], Id, Camps[b]);
				for (uint32_t Id : Camps[b].Faith)
				{
					if (Camps[a].Faith.size() < kMaxFaith && std::find(Camps[a].Faith.begin(), Camps[a].Faith.end(), Id) == Camps[a].Faith.end()) Camps[a].Faith.push_back(Id);
				}
				Merged = true;
			}
		}
		if (Merged)
		{
			IndexCamps();
		}
	}

	// ---- One NPC's day ----------------------------------------------------------------------

	bool Fertile(const Npc& P) const
	{
		const double Age = P.AgeYears();
		if (P.Female)
		{
			return Age >= 15.0 && Age < 45.0 && P.PregnantDays < 0.0 && Eco->Day() - P.LastBirthDay > 365.0 * 3.0;
		}
		return Age >= 15.0 && Age < 65.0;
	}

	static void UpdateLoneliness(Npc& P)
	{
		P.Loneliness = std::clamp(std::max(1.0f - static_cast<float>(P.BandSize - 1) / 8.0f, P.SocialNeed), 0.0f, 1.0f);
	}

	void Sense(Npc& P)
	{
		const Camp& C = Camps[CampSlot(P.Camp)];
		P.Fear = C.SeenDanger;
		UpdateLoneliness(P);

		std::array<float, kBrainInputs>& In = P.LastInputs;
		In[0] = 1.0f - P.Energy;
		In[1] = 1.0f - P.Water;
		In[2] = P.Fatigue;
		In[3] = P.Fear;
		In[4] = P.Loneliness;
		In[5] = Fertile(P) ? 1.0f : 0.0f;
		In[6] = C.SeenFood;
		In[7] = C.SeenGame;
		In[8] = C.SeenWater;
		In[9] = C.SeenSeason;
		In[10] = static_cast<float>(std::clamp(P.AgeYears() / 70.0, 0.0, 1.0));
		In[11] = P.Health;
		In[12] = std::clamp(static_cast<float>(P.BandSize) / 30.0f, 0.0f, 1.0f);
		In[13] = std::clamp(P.CarriedKg / 10.0f, 0.0f, 1.0f);
		In[14] = P.HuntSkill;
		In[15] = C.SeenStrangers;
		In[16] = C.LeaderStanding;
		In[17] = 1.0f;
		P.Shortfall = std::clamp(1.0f - (P.CarriedKg + C.Store / static_cast<float>(std::max<size_t>(1, C.Members.size()))) / (1.4f * 60.0f), 0.0f, 1.0f);
	}

	// The prefrontal cortex plans: it looks past today's needs to the coming months. With stores short it pushes
	// for gathering while the season is good, so there is food to dry and put by. The more working prefrontal neurons, the stronger the plan; silence them and it is gone.
public:
	static float Plan(const Npc& P, int Act)
	{
		const float Reach = RegionReach(P, kPrefrontal, 3);
		return Act == static_cast<int>(Action::Forage) ? Reach * 2.0f * P.Shortfall * P.LastInputs[9] : 0.0f; // LastInputs[9]: how good the season is.
	}
private:

	static int Decide(Npc& P, Rng& Dice)
	{
		const Genome& G = *P.Genes;
		const int Hidden = G.Hidden();
		for (int h = 0; h < Hidden; ++h)
		{
			float Sum = G.B1[h];
			const float* W = &G.W1[static_cast<size_t>(h) * kBrainInputs];
			for (int i = 0; i < kBrainInputs; ++i)
			{
				Sum += P.LastInputs[i] * W[i];
			}
			P.LastHidden[h] = Silenced(P, h) ? 0.0f : std::tanh(Sum);
		}
		const std::array<float, kBrainActions> Recall = Recalled(P, P.LastInputs);
		// A damaged prefrontal cortex weighs past experience less and acts on impulse (Phineas Gage).
		const float Frontal = Lost(P, kPrefrontal);
		std::array<float, kBrainActions> Logit{};
		float Top = -1e9f;
		for (int a = 0; a < kBrainActions; ++a)
		{
			float Sum = OutputBias(P, a) + ModulatorBias(P, a) + (1.0f - 0.75f * Frontal) * Recall[a] + Drive(P, P.LastInputs, a) + Plan(P, a);
			for (int h = 0; h < Hidden; ++h)
			{
				Sum += P.LastHidden[h] * OutputWeight(P, h, a);
			}
			Logit[a] = Sum / (G.Curiosity * ArousalTemperature(P) * (1.0f + Frontal));
			Top = std::max(Top, Logit[a]);
		}
		float Total = 0.0f;
		for (int a = 0; a < kBrainActions; ++a)
		{
			P.LastChoice[a] = std::exp(Logit[a] - Top);
			Total += P.LastChoice[a];
		}
		// Now and then anyone tries something at random, so no habit is ever completely lost.
		const float Random = 0.04f * G.Curiosity * Unmyelinated(P);
		for (float& C : P.LastChoice)
		{
			C = (1.0f - Random) * C / Total + Random / kBrainActions;
		}
		double Pick = Dice.Uniform();
		int Chosen = 0;
		while (Chosen < kBrainActions - 1 && (Pick -= P.LastChoice[Chosen]) > 0.0)
		{
			++Chosen;
		}
		P.LastAction = Chosen;
		P.ActionCounts[Chosen] += 1;
		return Chosen;
	}

	void Act(size_t Index, Camp& C, int Chosen, int Hunters, double& MeatForCamp)
	{
		Npc& P = Npcs[Index];
		switch (static_cast<Action>(Chosen))
		{
		case Action::Forage:
		{
			// Gather in the camp's square or one next to it, whichever has the most left.
			double BestLat = C.Lat;
			double BestLon = C.Lon;
			double Best = GatherableAt(C.Lat, C.Lon, Fishes(C));
			for (int d = 0; d < 4; ++d)
			{
				double La = 0.0;
				double Lo = 0.0;
				Offset(C.Lat, C.Lon, d * kPi / 2.0 + Dice.Range(-0.4, 0.4), 20.0, La, Lo);
				const double Avail = Eco->IsLand(La, Lo) ? GatherableAt(La, Lo, Fishes(C)) * 0.8 : 0.0; // Farther is more work.
				if (Avail > Best)
				{
					Best = Avail;
					BestLat = La;
					BestLon = Lo;
				}
			}
			const double Found = 6.0 * P.ForageSkill * std::min(1.0, Best / 500.0) * P.Own.Forage * Craft(P);
			Gathered[KeyOf(BestLat, BestLon)] += Found;
			P.CarriedKg = static_cast<float>(std::min(10.0 * P.Own.Carry, P.CarriedKg + Found));
			P.ForageSkill = std::min(1.0f, P.ForageSkill + 0.002f);
			P.Fatigue += 0.08f;
			break;
		}
		case Action::Hunt:
		{
			// Bigger hunting parties can take bigger animals and succeed more often.
			const int Party = std::max(1, Hunters);
			const double MaxMass = 250.0 * std::pow(static_cast<double>(Party), 1.5);
			const double Game = std::clamp(Eco->GameNear(C.Lat, C.Lon, MaxMass) / 300.0, 0.0, 1.0);
			const double Success = std::min(0.6, (0.05 + 0.05 * std::min(Party, 8)) * Game * (0.4 + P.HuntSkill) * P.Own.Hunt * Craft(P));
			P.HuntSkill = std::min(1.0f, P.HuntSkill + 0.003f);
			P.Fatigue += 0.15f;
			// Once the camp has all the meat it can eat today, nobody kills more; it would only rot.
			if (MeatForCamp < 4.0 * static_cast<double>(C.Members.size()) && Dice.Chance(Success))
			{
				const int Kind = Eco->KillOneAnimal(C.Lat, C.Lon, MaxMass, Dice);
				if (Kind >= 0)
				{
					MeatForCamp += Eco->GetSpecies()[Kind].BodyMassKg * 0.5;
					P.HuntSkill = std::min(1.0f, P.HuntSkill + 0.02f);
					P.Pleasure += 0.3f; // The thrill of a kill.
					++Kills;
					NoteHunt(Kind, Party, P.Kind);
				}
			}
			if (Dice.Chance(0.0001 * std::min(MaxMass, 2000.0) / 250.0))
			{
				P.Health -= 0.6f; // Gored, kicked or trampled.
				HeadInjury(P, Dice);
			}
			break;
		}
		case Action::Drink:
		{
			// Drink at camp, or walk to the wettest place within reach.
			double Best = WaterFor(C, C.Lat, C.Lon);
			for (int d = 0; d < 6 && Best < 0.5; ++d)
			{
				double La = 0.0;
				double Lo = 0.0;
				Offset(C.Lat, C.Lon, Dice.Range(0.0, 2.0 * kPi), 15.0, La, Lo);
				Best = std::max(Best, Eco->IsLand(La, Lo) ? Eco->WaterAt(La, Lo) : 0.0);
			}
			P.Water = std::min(1.0f, P.Water + static_cast<float>(Best) * 1.5f);
			P.Fatigue += 0.05f;
			break;
		}
		case Action::Rest:
			P.Fatigue -= 0.5f;
			break;
		case Action::ShareFood:
		{
			// Give half of what you carry to whoever in camp needs it most, leaning towards those you
			// trust and passing over anyone who has cheated you.
			int Hungriest = -1;
			float Best = -1e9f;
			for (int j : C.Members)
			{
				if (j == static_cast<int>(Index)) continue;
				const float T = P.TrustIn(Npcs[j].Id);
				const float Score = (1.0f - Npcs[j].Energy) + 0.3f * T;
				if (T > -0.3f && Score > Best)
				{
					Best = Score;
					Hungriest = j;
				}
			}
			if (Hungriest >= 0 && P.CarriedKg > 0.5f)
			{
				const float Give = P.CarriedKg * P.Genes->Kindness;
				P.CarriedKg -= Give;
				Npcs[Hungriest].CarriedKg = std::min(10.0f, Npcs[Hungriest].CarriedKg + Give);
				P.SocialNeed = std::max(0.0f, P.SocialNeed - 0.3f);
				Npcs[Hungriest].Feel(P.Id, 0.2f);
				P.Feel(Npcs[Hungriest].Id, 0.05f);
				if (!AnyShare && P.Kind == 0)
				{
					AnyShare = true;
					AddEvent("First NPC shares food with a hungry camp mate");
				}
			}
			break;
		}
		case Action::Explore:
		{
			// Scout a day's walk away and report back what the land is like.
			P.Heading += static_cast<float>(Dice.Range(-0.6, 0.6));
			double La = 0.0;
			double Lo = 0.0;
			// Rafts and boats let scouts reach land across the water.
			Offset(C.Lat, C.Lon, P.Heading, Dice.Range(30.0, 60.0) * C.Effects.Travel, La, Lo);
			const double Score = PlaceScore(La, Lo, C);
			if (Score < 0.0)
			{
				P.Heading += static_cast<float>(kPi * Dice.Range(0.5, 1.5));
			}
			else
			{
				P.Lat = La;
				P.Lon = Lo;
				P.Fear = std::max(P.Fear, static_cast<float>(std::clamp(Eco->PredatorsNear(La, Lo) / 40.0, 0.0, 1.0)));
				if (Score > C.ScoutScore)
				{
					C.ScoutScore = Score;
					C.ScoutLat = La;
					C.ScoutLon = Lo;
					P.Pleasure += 0.1f; // Finding somewhere good feels good.
				}
				if (P.Kind == 0) NoteRegion(La, Lo, &P);
			}
			P.Fatigue += 0.25f;
			break;
		}
		case Action::Hide:
			P.Fatigue += 0.05f;
			break;
		case Action::Socialize:
			if (P.BandSize > 1)
			{
				P.SocialNeed = 0.0f;
				P.Pleasure += 0.1f; // Company feels good.
				// Time together makes friends.
				const int j = C.Members[Dice.Next() % C.Members.size()];
				if (j != static_cast<int>(Index))
				{
					P.Feel(Npcs[j].Id, 0.03f);
					Npcs[j].Feel(P.Id, 0.03f);
				}
			}
			break;
		case Action::Teach:
			// A grown-up shows someone younger a skill they lack and can now take in, and some of how they go about things.
			if (P.BandSize > 1 && P.AgeYears() >= 15.0)
			{
				const int j = C.Members[Dice.Next() % C.Members.size()];
				Npc& Q = Npcs[static_cast<size_t>(j)];
				if (j != static_cast<int>(Index) && Q.AgeDays < P.AgeDays)
				{
					for (int k = 0; k < static_cast<int>(AllSkills().size()); ++k)
						if (Knows(P.Skills, k) && !Knows(Q.Skills, k) && CanDiscover(Q.Skills, k)) { Q.LearnSkill(k); break; }
					Blend(Q, P, 0.02f);
					Q.Feel(P.Id, 0.02f);
					P.Pleasure += 0.05f, P.Reputation += 0.01f; // Teaching is its own reward, and wins respect.
				}
			}
			break;
		case Action::Trade:
			// Barter with a band nearby: each side gives what it has plenty of for what it lacks.
			if (C.Neighbour)
			{
				P.CarriedKg = std::min(10.0f * P.Own.Carry, P.CarriedKg + 1.0f);
				P.Pleasure += 0.1f, P.Reputation += 0.01f;
			}
			P.Fatigue += 0.1f;
			break;
		case Action::Fight:
			// A raid on a band nearby: food taken, or a wound.
			if (C.Neighbour && P.AgeYears() >= 15.0)
			{
				if (Dice.Chance(0.5)) P.CarriedKg = std::min(10.0f * P.Own.Carry, P.CarriedKg + 3.0f), P.Pleasure += 0.1f, P.Reputation += 0.02f;
				else P.Health -= 0.3f, HeadInjury(P, Dice);
				P.Fear = std::min(1.0f, P.Fear + 0.2f);
			}
			P.Fatigue += 0.2f;
			break;
		}
	}

	// How much of the grown-ups' time in each camp goes to teaching, trading and fighting, from their brains' choices.
	void TallyWills()
	{
		for (Camp& C : Camps)
		{
			double T = 0.0, Tr = 0.0, F = 0.0;
			int N = 0;
			for (int i : C.Members)
			{
				const Npc& P = Npcs[static_cast<size_t>(i)];
				if (P.IsChild()) continue;
				T += P.LastChoice[static_cast<int>(Action::Teach)], Tr += P.LastChoice[static_cast<int>(Action::Trade)], F += P.LastChoice[static_cast<int>(Action::Fight)], ++N;
			}
			C.Teachers = N ? static_cast<float>(T / N) : 0.0f, C.Traders = N ? static_cast<float>(Tr / N) : 0.0f, C.Fighters = N ? static_cast<float>(F / N) : 0.0f;
		}
	}
	// A state's people's mean leaning to trade (Trade) or to fight (Fight), over its bands.
	std::unordered_map<uint32_t, float> StateWill(Action Which) const
	{
		std::unordered_map<uint32_t, std::pair<double, int>> Sum;
		for (const Camp& C : Camps)
			if (C.State && !C.Members.empty()) { auto& E = Sum[C.State]; E.first += Which == Action::Trade ? C.Traders : C.Fighters, ++E.second; }
		std::unordered_map<uint32_t, float> Will;
		for (const auto& [Id, E] : Sum) Will[Id] = static_cast<float>(E.first / E.second);
		return Will;
	}

	// Each camp's hunters over Days days: a party as big as the camp's hunters on an average day,
	// each hunter succeeding as often as in StepDay(). Meat goes to the camp.
	void HuntOverDays(const std::vector<std::array<float, kBrainActions>>& Shares, const std::vector<float>& HuntersIn, std::vector<double>& Meat, int Days)
	{
		std::vector<double> Chance(Camps.size(), 0.0);
		std::vector<double> Expected(Camps.size(), 0.0);
		for (size_t c = 0; c < Camps.size(); ++c)
		{
			if (HuntersIn[c] > 0.01f)
			{
				const int Party = std::max(1, static_cast<int>(std::lround(HuntersIn[c])));
				const double MaxMass = 250.0 * std::pow(static_cast<double>(Party), 1.5);
				const double Game = std::clamp(Eco->GameNear(Camps[c].Lat, Camps[c].Lon, MaxMass) / 300.0, 0.0, 1.0);
				Chance[c] = (0.05 + 0.05 * std::min(Party, 8)) * Game * HuntShare(Camps[c]);
			}
		}
		std::vector<double> Share(Npcs.size(), 0.0);
		for (size_t i = 0; i < Npcs.size(); ++i)
		{
			const int Slot = CampSlot(Npcs[i].Camp);
			const float Hunting = Shares[i][static_cast<int>(Action::Hunt)];
			if (Hunting > 0.01f && Chance[Slot] > 0.0)
			{
				Share[i] = std::min(0.6, Chance[Slot] * (0.4 + Npcs[i].HuntSkill) * Npcs[i].Own.Hunt * Craft(Npcs[i])) * Hunting * Days;
				Expected[Slot] += Share[i];
			}
		}
		std::vector<double> Landed(Camps.size(), 0.0);
		for (size_t c = 0; c < Camps.size(); ++c)
		{
			if (Expected[c] <= 0.0)
			{
				continue;
			}
			const int Party = std::max(1, static_cast<int>(std::lround(HuntersIn[c])));
			const int Wanted = static_cast<int>(Expected[c] + Dice.Uniform());
			// Hunters stop once the camp has all the meat it can eat; the rest would only rot.
			const double Enough = 2.0 * 4.0 * Days * static_cast<double>(Camps[c].Members.size());
			const std::vector<int> Killed = Eco->KillAnimals(Camps[c].Lat, Camps[c].Lon, 250.0 * std::pow(static_cast<double>(Party), 1.5), Wanted, Enough, Dice);
			for (size_t k = 0; k < Killed.size(); ++k)
			{
				if (Killed[k] > 0)
				{
					Meat[c] += Eco->GetSpecies()[k].BodyMassKg * 0.5 * Killed[k];
					Landed[c] += Killed[k];
					Kills += Killed[k];
					NoteHunt(static_cast<int>(k), Party, Camps[c].Kind);
				}
			}
		}
		// Each hunter gets the skill and the thrill of their part of the kills.
		for (size_t i = 0; i < Npcs.size(); ++i)
		{
			const int Slot = CampSlot(Npcs[i].Camp);
			if (Share[i] > 0.0)
			{
				const float Mine = static_cast<float>(Share[i] / Expected[Slot] * Landed[Slot]);
				Npcs[i].HuntSkill = std::min(1.0f, Npcs[i].HuntSkill + 0.02f * Mine);
				Npcs[i].Pleasure += 0.3f * Mine / Days;
			}
		}
	}

	// Days days of one NPC's own work, with Shares of the days on each action. Plant food gathered
	// per day goes to DailyFood; hunting is done by HuntOverDays(). Returns, as bits, the actions
	// done now and then that involve others (sharing, scouting, company), for Act() to carry out.
	static uint16_t WorkOverDays(Npc& P, const Camp& C, const std::array<float, kBrainActions>& Shares, float Hunters, int Days, float& DailyFood, Rng& Dice)
	{
		const float Foraging = Shares[static_cast<int>(Action::Forage)];
		if (Foraging > 0.01f)
		{
			DailyFood += static_cast<float>(ForageYield(P, C) * Foraging);
			P.ForageSkill = std::min(1.0f, P.ForageSkill + 0.002f * Days * Foraging);
		}
		const float Hunting = Shares[static_cast<int>(Action::Hunt)];
		if (Hunting > 0.01f)
		{
			// The camp's hunters go out together; see HuntOverDays().
			const double MaxMass = 250.0 * std::pow(static_cast<double>(std::max(1, static_cast<int>(std::lround(Hunters)))), 1.5);
			P.HuntSkill = std::min(1.0f, P.HuntSkill + 0.003f * Days * Hunting);
			if (Dice.Chance(OverDays(0.0001 * std::min(MaxMass, 2000.0) / 250.0 * Hunting, Days)))
			{
				P.Health -= 0.6f; // Gored, kicked or trampled.
				HeadInjury(P, Dice);
			}
		}
		uint16_t Occasional = 0;
		for (Action A : {Action::ShareFood, Action::Explore, Action::Socialize, Action::Teach, Action::Trade, Action::Fight})
		{
			if (Dice.Chance(OverDays(Shares[static_cast<int>(A)], Days)))
			{
				Occasional |= static_cast<uint16_t>(1 << static_cast<int>(A));
			}
		}
		return Occasional;
	}

	// A fertile woman with a fertile man in camp may conceive; more likely if she spent the day with others.
	void MaybeConceive(size_t Index, bool Socialized, int Days = 1) { MaybeConceive(Index, Socialized, Days, Dice); }
	// R: the dice to throw. Writes only her and her mate, who share her camp.
	void MaybeConceive(size_t Index, bool Socialized, int Days, Rng& R)
	{
		Npc& P = Npcs[Index];
		// Fewer children as the land around fills up, so numbers level off gently where food runs short.
		double Room = Camps[CampSlot(P.Camp)].Room;
		if (Settings.MaxPeople > 0)
		{
			Room *= 1.0 - static_cast<double>(Npcs.size()) / Settings.MaxPeople;
		}
		const Camp& Home = Camps[CampSlot(P.Camp)];
		if (const Polity* S = Home.State ? StateById(Home.State) : nullptr) Room *= S->Fertility;
		// Real fecundity: a girl's first cycles seldom lead to a baby, a woman in her twenties conceives in about
		// one cycle in four, and the chance falls through her thirties to near nothing by 45.
		const double Age = P.AgeYears();
		const double Fecund = Age < 17.0 ? 0.2 : (Age < 20.0 ? 0.6 : (Age < 30.0 ? 1.0 : std::max(0.1, 1.0 - (Age - 30.0) / 16.0)));
		if (!P.Female || !Fertile(P) || P.Energy < 0.4f || Room <= 0.0 ||
			!R.Chance(OverDays((Socialized ? 0.01 : 0.0025) * Fecund * Room * OtherKinds()[P.Kind].Fertility, Days)))
		{
			return;
		}
		int Mate = -1;
		int Seen = 0;
		double Best = 0.0;
		for (int j : Camps[CampSlot(P.Camp)].Members)
		{
			const Npc& Q = Npcs[j];
			// No brothers or sons (as far as anyone can tell, by mother).
			// She leans towards men she trusts and whom others think well of.
			if (!Q.Female && Fertile(Q) && (P.Mother == 0 || Q.Mother != P.Mother) && Q.Mother != P.Id)
			{
				// Couples tend to stay together: the father of her last child comes first if he's still here.
				const double Score = R.Uniform() + 0.5 * P.TrustIn(Q.Id) + 0.1 * std::min(Q.Reputation, 3.0f) + (Q.Id == P.BabyFather ? 0.7 : 0.0) + (Q.Id == P.Spouse ? 3.0 : 0.0) -
					(Q.Kind != P.Kind ? 0.8 : 0.0); // Seldom someone of another kind of human.
				if (Mate < 0 || Score > Best)
				{
					Best = Score;
					Mate = j;
				}
				++Seen;
			}
		}
		if (Mate < 0)
		{
			return;
		}
		P.Feel(Npcs[Mate].Id, 0.2f);
		Npcs[Mate].Feel(P.Id, 0.2f);
		P.PregnantDays = 0.0;
		if (!P.Spouse && !Npcs[Mate].Spouse) P.Spouse = Npcs[Mate].Id, Npcs[Mate].Spouse = P.Id; // They marry.
		P.BabyFather = Npcs[Mate].Id;
		P.BabyFatherGenes = Npcs[Mate].Genes;
		P.BabyFatherShare = Npcs[Mate].OtherShare;
		if (Npcs[Mate].Kind != P.Kind && !AnyMixedChild)
		{
			std::lock_guard<std::mutex> Lock(EventMutex); // Bands work this out side by side in Step.
			if (AnyMixedChild) return;
			AnyMixedChild = true;
			AddEvent(PersonName(P.Name) + ", " + KindName(P.Kind) + ", and " + PersonName(Npcs[Mate].Name) + ", " + KindName(Npcs[Mate].Kind) +
				", have a child together: the first child of two kinds of human");
		}
	}

	// Bands that know dogs or herding tame the wild animals around them, where those live; kept
	// herds walk with their band. Bands that plant sow the crops whose wild plants grow where they
	// are, and pick up their neighbours' crops if those grow there too.
	void KeepHerdsAndCrops(int Days)
	{
		const std::vector<Species>& All = Eco->GetSpecies();
		EverKept.resize(All.size(), false);
		const double TryTame = OverDays(1.0 / 500.0 / 365.0, Days);
		const double Borrow = OverDays(1.0 / 200.0 / 365.0, Days);
		const std::vector<Crop>& CropList = AllCrops();
		for (Camp& C : Camps)
		{
			if (C.Members.empty()) continue;
			for (size_t k = 0; k < All.size(); ++k)
			{
				const Species& K = All[k];
				if (K.TameSkill < 0 || !Knows(C.Known, K.TameSkill) || !Dice.Chance(TryTame)) continue;
				const uint32_t Herder = static_cast<uint32_t>(C.Id);
				if (Eco->Keeps(Herder, static_cast<int>(k)) || !Eco->Tame(static_cast<int>(k), Herder, C.Lat, C.Lon)) continue;
				if (!EverKept[k])
				{
					EverKept[k] = true;
					const Npc& P = Npcs[static_cast<size_t>(C.Members[Dice.Next() % C.Members.size()])];
					AddEvent(K.Companion ? "First dogs: " + PersonName(P.Name) + "'s band raises " + Lower(K.TamedFrom) + " pups at its camp"
										 : "First kept " + Lower(K.Name) + " herd: " + PersonName(P.Name) + "'s band tames " + Lower(K.TamedFrom) + " near its camp");
					Remember(P, K.Companion ? "raised the first dogs from wolf pups" : "was among the first to keep " + Lower(K.Name) + ", tamed from " + Lower(K.TamedFrom));
				}
			}
			if (!Knows(C.Known, 25)) continue; // Planting.
			uint16_t Add = 0;
			for (size_t k = 0; k < CropList.size(); ++k)
			{
				if (CropList[k].Wild.Contains(C.Lat, C.Lon)) Add |= static_cast<uint16_t>(1u << k);
			}
			if (C.Neighbour != 0 && CampSlots.count(C.Neighbour) && Dice.Chance(Borrow))
			{
				const uint16_t Theirs = Camps[static_cast<size_t>(CampSlot(C.Neighbour))].Crops;
				for (size_t k = 0; k < CropList.size(); ++k)
				{
					if ((Theirs >> k & 1u) && CropList[k].Grows(C.Lat)) Add |= static_cast<uint16_t>(1u << k);
				}
			}
			const uint16_t New = static_cast<uint16_t>(Add & ~C.Crops);
			C.Crops |= Add;
			for (size_t k = 0; k < CropList.size(); ++k)
			{
				if (!(New >> k & 1u) || (EverSown >> k & 1u)) continue;
				EverSown |= static_cast<uint16_t>(1u << k);
				const Npc& P = Npcs[static_cast<size_t>(C.Members[Dice.Next() % C.Members.size()])];
				AddEvent("First " + std::string(CropList[k].Name) + " sown, by " + PersonName(P.Name) + "'s band, from the wild plants around its camp");
				Remember(P, "was among the first to sow " + std::string(CropList[k].Name));
			}
		}
		// Herds follow their band; a merged band's herds pass to the nearest band, else they go wild.
		Eco->FollowHerders([&](uint32_t Herder, double& Lat, double& Lon, double& Keepers) -> uint32_t
		{
			auto It = CampSlots.find(static_cast<int>(Herder));
			const Camp* Best = It == CampSlots.end() || Camps[static_cast<size_t>(It->second)].Members.empty() ? nullptr : &Camps[static_cast<size_t>(It->second)];
			for (size_t c = 0; !Best && c < Camps.size(); ++c)
			{
				const Camp& O = Camps[c];
				if (!O.Members.empty() && std::abs(O.Lat - Lat) < 1.0 && std::abs(O.Lon - Lon) < 1.0) Best = &O;
			}
			if (!Best) return 0;
			Lat = Best->Lat;
			Lon = Best->Lon;
			Keepers = static_cast<double>(Best->Members.size());
			return static_cast<uint32_t>(Best->Id);
		});
	}

	// The firsts are the NPCs' own: hunts by the other kinds of human don't count.
	void NoteHunt(int Kind, int Party, uint8_t HunterKind)
	{
		if (HunterKind != 0) return;
		SpeciesHunted.resize(Eco->GetSpecies().size(), false); // Grows when a newer build adds kinds.
		if (SpeciesHunted[Kind] || Eco->GetSpecies()[Kind].TameSkill >= 0) // Killing a kept animal isn't a hunt.
		{
			return;
		}
		SpeciesHunted[Kind] = true;
		const std::string& Name = Eco->GetSpecies()[Kind].Name;
		AddEvent(AnyHunt ? "First " + Name + " hunted (party of " + std::to_string(Party) + ")"
						 : "First successful hunt: a " + Name + ", by a party of " + std::to_string(Party));
		AnyHunt = true;
	}

	// A young child stays with its mother, or another woman of the camp if she has died.
	int FindCarer(size_t Index) const
	{
		const Npc& Child = Npcs[Index];
		int Carer = -1;
		for (int j : Camps[CampSlot(Child.Camp)].Members)
		{
			const Npc& Q = Npcs[j];
			if (Q.Id == Child.Mother)
			{
				return j;
			}
			if (Carer < 0 && Q.Female && Q.AgeYears() >= 15.0 && Child.AgeYears() >= 1.0)
			{
				Carer = j;
			}
		}
		return Carer;
	}

	// A young child's father and its mother's mother, if alive and in the same camp (-1 if not).
	std::array<int, 2> KinOf(const Npc& Child, const Npc& Mum) const
	{
		std::array<int, 2> Kin = {-1, -1};
		const uint32_t Ids[2] = {Child.Father, Mum.Mother};
		for (int k = 0; k < 2; ++k)
		{
			const Npc* Q = Ids[k] ? Find(Ids[k]) : nullptr;
			if (Q && Q->Camp == Child.Camp && !Q->IsChild()) Kin[k] = static_cast<int>(Q - Npcs.data());
		}
		return Kin;
	}

	// Children play with others their age and grow up as friends.
	void Play(Npc& Child, int Days)
	{
		const std::vector<int>& M = Camps[CampSlot(Child.Camp)].Members;
		Npc& Other = Npcs[static_cast<size_t>(M[Dice.Next() % M.size()])];
		if (&Other != &Child && Other.IsChild())
		{
			const float D = static_cast<float>(0.02 * Days);
			Child.Feel(Other.Id, D);
			Other.Feel(Child.Id, D);
			// Play is practice: chasing, hiding and make-believe hunts build skill, and the younger copy the older.
			const float Practice = static_cast<float>(0.0001 * Days);
			Child.HuntSkill = std::min(1.0f, Child.HuntSkill + Practice), Child.ForageSkill = std::min(1.0f, Child.ForageSkill + Practice);
			if (Other.AgeDays > Child.AgeDays) Blend(Child, Other, static_cast<float>(OverDays(0.01, Days)));
		}
	}

	void BeCaredFor(size_t Index)
	{
		Npc& Child = Npcs[Index];
		const int Carer = FindCarer(Index);
		if (Carer < 0)
		{
			return;
		}
		Npc& Mum = Npcs[Carer];
		Child.Water = std::max(Child.Water, Mum.Water);
		Child.Fatigue = 0.1f; // Carried, and sleeps when tired.
		Child.LastAction = Mum.LastAction;
		// The whole camp feeds its children: the carer first, then anyone with food to spare, each
		// keeping a day's meal for themselves. Only then does the carer give from her own reserves,
		// and only while she is well fed, so mothers don't starve feeding their young.
		float Wanted = std::min(1.5f, (1.0f - Child.Energy) * 5.0f);
		auto Give = [&](Npc& Q)
		{
			const float Spare = std::min(Wanted, std::max(0.0f, Q.CarriedKg - 3.0f));
			Q.CarriedKg -= Spare;
			Child.Energy += Spare * 0.2f;
			Wanted -= Spare;
		};
		Give(Mum);
		// Then the child's father and grandmother, who come to be loved for it, then anyone.
		const std::array<int, 2> Kin = KinOf(Child, Mum);
		for (int k : Kin)
		{
			if (k < 0 || k == Carer || Wanted <= 0.0f) continue;
			const float Before = Wanted;
			Give(Npcs[static_cast<size_t>(k)]);
			if (Wanted < Before) Child.Feel(Npcs[static_cast<size_t>(k)].Id, 0.01f);
		}
		for (int j : Camps[CampSlot(Child.Camp)].Members)
		{
			if (Wanted <= 0.0f)
			{
				break;
			}
			if (j != Carer && j != Kin[0] && j != Kin[1] && !Npcs[j].IsChild())
			{
				Give(Npcs[j]);
			}
		}
		if (Dice.Chance(0.05)) Play(Child, 1);
		const float FromMum = std::min(1.0f - Child.Energy, std::max(0.0f, Mum.Energy - 0.5f) * 0.5f);
		Child.Energy += FromMum;
		Mum.Energy -= FromMum * 0.5f;
		// Children pick up their carer's habits.
		Blend(Child, Mum, 0.02f);
	}

	void LiveThroughDay(Npc& P, int Chosen)
	{
		// Eat from what is carried, a day's worth at most.
		const float Hungry = 1.0f - P.Energy;
		const float Eat = std::min({P.CarriedKg, 3.0f, Hungry * 5.0f});
		P.CarriedKg = (P.CarriedKg - Eat) * 0.85f; // Food spoils.
		P.Energy += Eat * 0.2f;

		if (P.IsChild() && Chosen < 0)
		{
			P.Energy -= 0.15f; // Small bodies need less.
		}
		else
		{
			const bool Busy = Chosen == static_cast<int>(Action::Hunt) || Chosen == static_cast<int>(Action::Explore) || Chosen == static_cast<int>(Action::Fight);
			P.Energy -= Busy ? 0.32f : (Chosen == static_cast<int>(Action::Rest) ? 0.22f : 0.27f);
		}
		P.Energy -= ExtraBurn(P);
		P.Water -= 0.3f;
		if (WaterFor(Camps[CampSlot(P.Camp)], P.Lat, P.Lon) > 0.4)
		{
			P.Water += 0.25f; // Streams and pools along the way.
		}
		P.Fatigue += 0.02f; // A night's sleep is included; this is what builds up over days.
		P.SocialNeed = std::min(1.0f, P.SocialNeed + 0.03f);

		if (P.Energy <= 0.0f) P.Health -= 0.04f;
		if (P.Water <= 0.0f) P.Health -= 0.15f;
		if (P.Fatigue >= 1.0f) P.Health -= 0.01f;
		if (P.Energy > 0.3f && P.Water > 0.3f && P.Fatigue < 0.8f) P.Health += 0.02f;

		P.Energy = std::clamp(P.Energy, 0.0f, 1.0f);
		P.Water = std::clamp(P.Water, 0.0f, 1.0f);
		P.Fatigue = std::clamp(P.Fatigue, 0.0f, 1.0f);
		P.Health = std::clamp(P.Health, 0.0f, 1.0f);
		P.AgeDays += 1.0;
		if (P.PregnantDays >= 0.0)
		{
			P.PregnantDays += 1.0;
			P.Energy -= 0.03f;
		}
	}

	// Over weeks a band ranges over its camp's square and the four around it, so it gathers from all five.
	void FindForage(Camp& C)
	{
		C.ForageSquares[0] = KeyOf(C.Lat, C.Lon);
		double Total = GatherableAt(C.Lat, C.Lon, Fishes(C));
		for (int d = 0; d < 4; ++d)
		{
			double La = 0.0;
			double Lo = 0.0;
			Offset(C.Lat, C.Lon, d * kPi / 2.0, 28.0, La, Lo);
			C.ForageSquares[d + 1] = KeyOf(La, Lo);
			Total += Eco->IsLand(La, Lo) ? GatherableAt(La, Lo, Fishes(C)) * 0.8 : 0.0; // Farther is more work.
		}
		C.ForageKg = static_cast<float>(Total / 5.0);
	}

	void GatherFrom(const Camp& C, double Kg)
	{
		for (int64_t Key : C.ForageSquares)
		{
			Gathered[Key] += Kg / 5.0;
		}
	}

	// Plant food an NPC gathers in a full day at its camp's best spot.
	static double ForageYield(const Npc& P, const Camp& C) { return 6.0 * P.ForageSkill * std::min(1.0, C.ForageKg / 500.0) * P.Own.Forage * Craft(P); }

	// The wettest place within a short walk of camp.
	double BestWaterNear(double Lat, double Lon)
	{
		double Best = Eco->WaterAt(Lat, Lon);
		for (int d = 0; d < 6 && Best < 0.5; ++d)
		{
			double La = 0.0;
			double Lo = 0.0;
			Offset(Lat, Lon, Dice.Range(0.0, 2.0 * kPi), 15.0, La, Lo);
			Best = std::max(Best, Eco->IsLand(La, Lo) ? Eco->WaterAt(La, Lo) : 0.0);
		}
		return Best;
	}

	// Days days of needs for an NPC spending Shares of its days on each action (null for a child
	// being looked after), gathering DailyFood a day and getting Meat a day from the camp. Extra
	// days needed for fetching water and resting earn nothing. If that isn't enough to feed itself
	// and the Dependents it looks after, it spends spare days gathering (ForagePerDay full time),
	// adding what it gathers that way to ExtraFound. Still short, it eats from its band's store, up to
	// StoreShare, adding what it takes to FromStore. Returns the food left over at the end.
	float LiveThroughDays(Npc& P, const std::array<float, kBrainActions>* Shares, float DailyFood, float Meat, float BestWater, int Days,
		float ForagePerDay = 0.0f, int Dependents = 0, float* ExtraFound = nullptr, float StoreShare = 0.0f, float* FromStore = nullptr) const
	{
		// Food burned a day, and the effort that builds tiredness, for each action.
		static const float Burns[kBrainActions] = {0.27f, 0.32f, 0.27f, 0.22f, 0.27f, 0.32f, 0.27f, 0.27f, 0.25f, 0.30f, 0.35f};
		static const float Effort[kBrainActions] = {0.08f, 0.15f, 0.05f, 0.0f, 0.0f, 0.25f, 0.05f, 0.0f, 0.03f, 0.1f, 0.3f};
		float Burn = 0.15f; // Small bodies need less.
		float Work = 0.02f;
		float Resting = 0.0f;
		float Drinking = 0.0f;
		if (Shares)
		{
			Burn = 0.0f;
			for (int a = 0; a < kBrainActions; ++a)
			{
				Burn += (*Shares)[a] * Burns[a];
				Work += (*Shares)[a] * Effort[a];
			}
			Resting = (*Shares)[static_cast<int>(Action::Rest)];
			Drinking = (*Shares)[static_cast<int>(Action::Drink)];
		}
		Burn = std::max(0.05f, Burn + ExtraBurn(P));
		if (P.PregnantDays >= 0.0)
		{
			Burn += 0.03f;
		}

		// Water: streams along the way cover some of it; the rest means walking to water.
		const float Loss = WaterFor(Camps[CampSlot(P.Camp)], P.Lat, P.Lon) > 0.4 ? 0.05f : 0.3f;
		const float DrinkShare = std::min(1.0f, Loss / std::max(0.01f, 1.5f * BestWater));
		float ThirstyDays = 0.0f;
		// Water trips the brain did not plan for come late: someone who never thinks to drink goes thirsty part of the time.
		const float Unplanned = Shares ? std::max(0.0f, std::min(DrinkShare, 0.6f) - Drinking) / std::max(0.01f, std::min(DrinkShare, 0.6f)) : 0.0f;
		if (DrinkShare < 0.6f)
		{
			P.Water = std::max(P.Water, 0.75f - 0.4f * Unplanned); // Thirsty, but not so short of water that wounds and hunger never heal.
		}
		else
		{
			const float Short = Loss * Days * std::max(0.0f, 1.0f - std::max(0.6f, Drinking) / DrinkShare); // More time on water trips brings more water.
			ThirstyDays = std::max(0.0f, (Short - P.Water) / Loss);
			P.Water = std::max(0.0f, P.Water - Short);
		}

		// Effort builds tiredness, which a day's rest takes away. Rest and water trips beyond what the
		// brain already planned for come out of working days.
		const float RestNeeded = Work / (Work + 0.5f);
		P.Fatigue = std::clamp(0.2f + Work - Resting, 0.0f, 1.0f);
		const float Lost = std::max(0.0f, RestNeeded - Resting) + std::max(0.0f, std::min(DrinkShare, 0.6f) - Drinking);

		// Food: eat what is carried and found, up to a day's worth a day.
		float Food = P.CarriedKg + (DailyFood * std::max(0.0f, 1.0f - Lost) + Meat) * Days;
		const float Needed = (Burn / 0.2f + 0.75f * Dependents) * Days + (1.0f - P.Energy) * 5.0f;
		if (Shares && Food < Needed && ForagePerDay > 0.0f)
		{
			// Hunger wins: days not needed for gathering, rest or water go to gathering, even hunting
			// days, since a hunter who comes back empty-handed for weeks goes looking for roots instead.
			const float Busy = (*Shares)[static_cast<int>(Action::Forage)] + std::max(RestNeeded, Resting) + std::max(std::min(DrinkShare, 0.6f), Drinking);
			const float Extra = std::min(std::max(0.0f, 1.0f - Busy), (Needed - Food) / (ForagePerDay * Days));
			Food += Extra * ForagePerDay * Days;
			*ExtraFound += Extra * ForagePerDay * Days;
		}
		if (FromStore && Food < Needed && StoreShare > 0.0f)
		{
			// The band's store feeds the hungry as they go short, not after a month of hunger has already killed them.
			const float Take = std::min(StoreShare, Needed - Food);
			Food += Take;
			*FromStore += Take;
		}
		const float Eat = std::min({Food, 3.0f * Days, Burn * Days / 0.2f + (1.0f - P.Energy) * 5.0f});
		const float EnergyLeft = P.Energy + Eat * 0.2f - Burn * Days;
		const float HungryDays = EnergyLeft < 0.0f ? -EnergyLeft / Burn : 0.0f;
		P.Energy = std::clamp(EnergyLeft, 0.0f, 1.0f);

		P.Health -= 0.04f * HungryDays + 0.15f * ThirstyDays;
		const float GoodDays = std::max(0.0f, Days - HungryDays - ThirstyDays);
		if (P.Energy > 0.3f && P.Water > 0.3f)
		{
			P.Health += 0.02f * GoodDays;
		}
		P.Health = std::clamp(P.Health, 0.0f, 1.0f);
		P.SocialNeed = std::min(1.0f, P.SocialNeed + 0.03f * Days);
		P.AgeDays += Days;
		if (P.PregnantDays >= 0.0)
		{
			P.PregnantDays += Days;
		}
		return Food - Eat;
	}

	// Planning ahead: bands that know how to dry and smoke food put by what they can't carry, and
	// draw on it when people go hungry, so a good season tides them over a lean one.
	// shortcut: only in multi-day steps (long runs); the daily viewer step keeps no store.
	void StoreFood(const std::vector<int>& Carer, const std::vector<float>& Spare, int Days)
	{
		constexpr int kDrying = 15;
		const float Keep = static_cast<float>(std::pow(0.995, Days)); // Dried food lasts months, not years.
		for (Camp& C : Camps) C.Store *= Keep;
		for (size_t i = 0; i < Npcs.size() && i < Carer.size(); ++i)
		{
			Npc& P = Npcs[i];
			Camp& C = Camps[CampSlot(P.Camp)];
			if (!Knows(C.Known, kDrying)) continue;
			if (Carer[i] < 0) C.Store += std::max(0.0f, Spare[i] * 0.85f - P.CarriedKg) * 0.5f; // Half survives drying.
			C.Store = std::min(C.Store, 200.0f * static_cast<float>(C.Members.size()));
			if (P.Energy < 0.4f && C.Store > 0.0f)
			{
				const float Take = std::min(C.Store, std::max(0.0f, 10.0f * P.Own.Carry - P.CarriedKg));
				C.Store -= Take;
				P.CarriedKg += Take;
				if (Take > 0.0f && !AnyStore)
				{
					AnyStore = true;
					AddEvent(PersonName(P.Name) + " eats from food their band dried and stored in better days: the first planning for a lean season");
				}
			}
		}
	}

	// A young child over Days days: fed from its carer's leftovers, then the camp's, then its carer's own reserves.
	void BeCaredForDays(size_t Index, size_t CarerIndex, std::vector<float>& Spare, int Days)
	{
		Npc& Child = Npcs[Index];
		Npc& Mum = Npcs[CarerIndex];
		Child.Water = std::max(Child.Water, Mum.Water);
		Child.LastAction = Mum.LastAction;
		float Wanted = 0.75f * Days + (1.0f - Child.Energy) * 5.0f;
		float Given = 0.0f;
		auto Give = [&](size_t j)
		{
			const float Take = std::min(Wanted, std::max(0.0f, Spare[j]));
			Spare[j] -= Take;
			Given += Take;
			Wanted -= Take;
		};
		Give(CarerIndex);
		// Then the child's father and grandmother, who come to be loved for it, then anyone.
		const std::array<int, 2> Kin = KinOf(Child, Mum);
		for (int k : Kin)
		{
			if (k < 0 || k == static_cast<int>(CarerIndex) || Wanted <= 0.0f) continue;
			const float Before = Wanted;
			Give(static_cast<size_t>(k));
			if (Wanted < Before) Child.Feel(Npcs[static_cast<size_t>(k)].Id, static_cast<float>(0.01 * Days));
		}
		for (int j : Camps[CampSlot(Child.Camp)].Members)
		{
			if (Wanted <= 0.0f)
			{
				break;
			}
			if (j != static_cast<int>(CarerIndex) && j != Kin[0] && j != Kin[1] && !Npcs[j].IsChild())
			{
				Give(static_cast<size_t>(j));
			}
		}
		Play(Child, Days);
		const float FromMum = std::min(1.0f - Child.Energy, std::max(0.0f, Mum.Energy - 0.5f) * 0.5f);
		Child.Energy += FromMum;
		Mum.Energy -= FromMum * 0.5f;
		Child.CarriedKg = 0.0f;
		LiveThroughDays(Child, nullptr, Given / Days, 0.0f, 1.0f, Days);
		Child.Fatigue = 0.1f;
		Blend(Child, Mum, static_cast<float>(OverDays(0.02, Days)));
	}

	// How quick-witted an NPC is: bigger brains find and learn new skills faster.
	// A bigger brain also pays its owner directly: a little more food from the same work, up to 60% more.
	static double Craft(const Npc& P) { return std::clamp(0.85 + 0.15 * Smarts(P), 0.6, 1.6); }
	static double Smarts(const Npc& P) { return static_cast<double>(P.BrainSize()) / kBrainHidden; }

	// When each skill became findable, read back from the firsts: the latest first discovery of
	// what it builds on (year 0 for what was known from the start); -1 if something is still unknown.
	std::vector<double> FindableFromFirsts() const
	{
		const std::vector<Skill>& List = AllSkills();
		std::vector<double> Found(List.size(), 0.0);
		for (size_t k = 0; k < List.size(); ++k)
		{
			if (!Knows(EverKnown, static_cast<int>(k))) Found[k] = -1.0;
			const std::string Text = "First discovery of " + std::string(List[k].Name);
			for (const auto& F : Events)
				if (F.Text == Text) { Found[k] = F.Year; break; }
		}
		std::vector<double> Out(List.size(), 0.0);
		for (size_t k = 0; k < List.size(); ++k)
			for (int N : List[k].Needs)
				Out[k] = Found[static_cast<size_t>(N)] < 0.0 || Out[k] < 0.0 ? -1.0 : std::max(Out[k], Found[static_cast<size_t>(N)]);
		return Out;
	}

	// Over Days days, each person may hit on a skill they have what it takes for, and picks up
	// skills others in camp know. Young children are too small to learn them.
	void LearnSkills(int Days)
	{
		const std::vector<Skill>& List = AllSkills();
		const int Count = static_cast<int>(List.size());
		// Odds a year for one person of average wits and curiosity: kPacePeople who know what a skill
		// builds on find it in YearsToFind on average. The reference scales with the density setting,
		// so a denser world isn't also a faster one.
		// Beyond that many able people the world finds things no faster: the real pace already counts
		// everyone alive then, and a run that grows past the reference would race ahead of history.
		// Only people able to make the find count, so a skill isn't held back by the many who can't.
		constexpr double kPacePeople = 3000.0;
		const double PaceRef = kPacePeople * Settings.PeoplePerKm2 / 0.0003;
		std::array<int, kMaxSkills> Able{};
		constexpr size_t kBlock = 4096;
		std::vector<std::array<int, kMaxSkills>> BlockAble((Npcs.size() + kBlock - 1) / kBlock);
		InParallel(BlockAble.size(), [&](size_t b)
		{
			for (size_t i = b * kBlock; i < std::min(Npcs.size(), (b + 1) * kBlock); ++i)
				if (Npcs[i].AgeYears() >= 5.0)
					for (int k = 0; k < Count; ++k) BlockAble[b][static_cast<size_t>(k)] += CanDiscover(Npcs[i].Skills, k);
		});
		for (const auto& B : BlockAble)
			for (int k = 0; k < Count; ++k) Able[static_cast<size_t>(k)] += B[static_cast<size_t>(k)];
		// The chance grows with time since a skill became findable (a Weibull wait of shape 3 with
		// mean YearsToFind), so a first find long before its time is rare, and so is one long overdue.
		const double Now = Eco->Years();
		if (Findable.empty()) Findable = FindableFromFirsts(); // A new run, or a save from before they were kept.
		Findable.resize(static_cast<size_t>(Count), -1.0);
		std::array<double, kMaxSkills> TierOdds{};
		for (int k = 0; k < Count; ++k)
		{
			const auto& Needs = List[k].Needs;
			if (Findable[k] < 0.0 && std::all_of(Needs.begin(), Needs.end(), [&](int N) { return Knows(EverKnown, N); })) Findable[k] = Now;
			if (Findable[k] < 0.0) continue;
			// Something once known and lost comes back sooner than it was first found: someone half
			// remembers it, or finds the old work.
			constexpr double kRefindYears = 2000.0;
			const double Wait = Knows(EverKnown, k) && !Knows(KnownNow, k) ? std::min(List[k].YearsToFind, kRefindYears) : List[k].YearsToFind;
			const double Scale = Wait / (0.893 * Settings.DiscoveryPace); // The mean of shape 3 is 0.893 x scale.
			// Long overdue (past 3 scales, almost never reached) the chance stops growing.
			const double T = std::min(3.0, (Now - Findable[k]) / Scale + 1.0 / 365.0);
			TierOdds[k] = 3.0 * T * T / Scale / std::max(PaceRef, static_cast<double>(Able[static_cast<size_t>(k)]));
		}
		// Planting needs a warm, steady climate: in an ice age, seasons swing too hard to bet on a crop.
		constexpr int kPlanting = 25;
		if (Eco->IceCover() > 0.15) TierOdds[kPlanting] = 0.0;
		// Wits and curiosity decide who finds things, not how fast the world does: brains grew
		// across the run, and history's pace already includes what minds could do.
		std::vector<float> Scholar(Camps.size(), 1.0f);
		std::vector<SkillSet> Books(Camps.size(), SkillSet(0));
		for (size_t c = 0; c < Camps.size(); ++c)
			if (Camps[c].State)
			{
				Scholar[c] = static_cast<float>(Scholarship(Camps[c]));
				if (const Polity* S = StateById(Camps[c].State)) Books[c] = PrintedFor(*S);
			}
		double MeanGift = 0.0;
		for (const Npc& P : Npcs) MeanGift += Smarts(P) * Smarts(P) * P.Genes->Curiosity * Scholar[static_cast<size_t>(CampSlot(P.Camp))];
		MeanGift = Npcs.empty() ? 1.0 : std::max(1e-6, MeanGift / static_cast<double>(Npcs.size()));
		// Everyone at once on all cores, each with their own dice so the result doesn't depend on
		// how the work is split; first finds, which touch the whole world's record, are noted after.
		std::vector<int8_t> Found(Npcs.size(), -1);
		const uint64_t Today = static_cast<uint64_t>(Eco->Day());
		InParallel(Npcs.size(), [&](size_t Index)
		{
			Npc& P = Npcs[Index];
			if (P.AgeYears() < 5.0)
			{
				return;
			}
			Rng Mine(BaseSeed ^ (Today * 0xA24BAED4963EE407ull) ^ (static_cast<uint64_t>(P.Id) * 0x9FB21C651E98DF25ull));
			const double Wits = Smarts(P);
			const Camp& C = Camps[CampSlot(P.Camp)];
			// Something new: rarer the deeper it is, likelier for the curious and the clever.
			double Total = 0.0;
			std::array<double, kMaxSkills> Odds{};
			for (int k = 0; k < Count; ++k)
			{
				if (CanDiscover(P.Skills, k))
				{
					Odds[k] = TierOdds[k] * Days / 365.0 * Wits * Wits * P.Genes->Curiosity * Scholar[static_cast<size_t>(CampSlot(P.Camp))] / MeanGift;
					Total += Odds[k];
				}
			}
			double Pick = Mine.Uniform();
			if (Pick < Total)
			{
				for (int k = 0; k < Count; ++k)
				{
					if ((Pick -= Odds[k]) < 0.0)
					{
						P.LearnSkill(k);
						Found[Index] = static_cast<int8_t>(k);
						break;
					}
				}
			}
			// Something others in camp, or in camps nearby, already know, once what it builds on is known.
			const SkillSet Written = Books[static_cast<size_t>(CampSlot(P.Camp))];
			const SkillSet Missing = (C.Known | C.Nearby | Written) & ~P.Skills;
			if (Missing)
			{
				// Bands whose grown-ups spend time teaching pass skills on faster.
				const double InCamp = OverDays(std::min(0.5, 0.002 * C.Effects.Teaching * Wits * (1.0 + 4.0 * C.Teachers)), Days);
				const double Neighbours = OverDays(std::min(0.5, 0.0002 * C.Effects.Teaching * Wits), Days);
				for (int k = 0; k < Count; ++k)
				{
					if (Knows(Missing, k) && CanDiscover(P.Skills, k) && Mine.Chance(Knows(C.Known, k) || Knows(Written, k) ? InCamp : Neighbours))
					{
						P.LearnSkill(k);
					}
				}
			}
		});
		for (size_t i = 0; i < Npcs.size(); ++i)
			if (Found[i] >= 0) Discover(Npcs[i], Found[i]);
		NoteSkills();
	}


	// ---- Inventions -------------------------------------------------------------------------

	static uint32_t MaterialKey(int M) { return 0x1000000u | static_cast<uint32_t>(M); }
	static uint32_t InventionKey(uint32_t Id) { return 0x2000000u | Id; }
	static uint32_t ConceptKey(int K) { return 0x3000000u | static_cast<uint32_t>(K); }

	// Words a band coins the first time it has something new to tell: its vocabulary grows with its story.
	static const std::vector<const char*>& Concepts()
	{
		static const std::vector<const char*> List = {"make", "lead", "teach", "find", "arrive", "us", "the dead", "the sea", "the cold",
			"the land", "beast", "animal", "the moon", "the stars"};
		return List;
	}
	enum ConceptWord { Make, Lead, Teach, FindIt, Arrive, Us, TheDead, TheSea, TheCold, TheLand, Beast, Animal, TheMoon, TheStars };

	// The band's word for a concept, coined now if they have none.
	uint16_t Coin(Camp& C, int K)
	{
		if (const uint16_t* W = WordFor(C, ConceptKey(K))) return *W;
		const uint16_t W = static_cast<uint16_t>(Dice.Next());
		Name(C, ConceptKey(K), W);
		return W;
	}

	// The band's word for a belief subject: one of its first words where there is one, else coined.
	uint16_t SubjectWord(Camp& C, int Subject)
	{
		static const int Slots[] = {-TheDead, 12, 13, 0, 4, -TheLand, -Beast, -Animal, -TheSea, -TheCold, 6, -TheMoon, -TheStars};
		if (Subject >= SubjectCount())
		{
			const uint16_t* W = WordFor(C, MaterialKey(Subject - SubjectCount()));
			return W ? *W : Coin(C, TheLand);
		}
		const int S = Slots[Subject];
		return S > 0 || Subject == 3 ? C.Words[static_cast<size_t>(S)] : Coin(C, -S);
	}

	// A sentence in the band's own speech, with a word-by-word gloss. Each language's word order
	// (doer-deed-thing, doer-thing-deed or deed-doer-thing) drifts with its words for come and go.
	static std::string Say(const Camp& C, std::pair<uint16_t, std::string> Doer, std::pair<uint16_t, std::string> Deed, std::pair<uint16_t, std::string> Thing)
	{
		const int Order = (C.Words[7] ^ C.Words[8]) % 3;
		const std::pair<uint16_t, std::string>* Parts[3] = {&Doer, &Deed, &Thing};
		if (Order == 1) std::swap(Parts[1], Parts[2]);
		if (Order == 2) std::swap(Parts[0], Parts[1]);
		std::string Said, Gloss;
		for (const auto* P : Parts)
		{
			Said += (Said.empty() ? "" : " ") + SayWord(P->first);
			Gloss += (Gloss.empty() ? "" : " ") + P->second;
		}
		Said[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(Said[0])));
		return " (in their words: \"" + Said + "\", " + Gloss + ")";
	}
	static std::pair<uint16_t, std::string> NameWord(const Npc& P) { return {P.Name, PersonName(P.Name)}; }

	static const uint16_t* WordFor(const Camp& C, uint32_t Key)
	{
		auto It = std::lower_bound(C.Lexicon.begin(), C.Lexicon.end(), Key, [](const auto& E, uint32_t K) { return E.first < K; });
		return It != C.Lexicon.end() && It->first == Key ? &It->second : nullptr;
	}
	static void Name(Camp& C, uint32_t Key, uint16_t Word)
	{
		auto It = std::lower_bound(C.Lexicon.begin(), C.Lexicon.end(), Key, [](const auto& E, uint32_t K) { return E.first < K; });
		if (It != C.Lexicon.end() && It->first == Key) return;
		C.Lexicon.insert(It, {Key, Word});
	}
	static bool HasInvention(const Camp& C, uint32_t Id) { return std::binary_search(C.Inventions.begin(), C.Inventions.end(), Id); }

	// A band takes up something another band makes, along with the other band's word for it.
	static void TakeUp(Camp& C, uint32_t Id, const Camp& From)
	{
		if (HasInvention(C, Id)) return;
		C.Inventions.insert(std::upper_bound(C.Inventions.begin(), C.Inventions.end(), Id), Id);
		const uint16_t* W = WordFor(From, InventionKey(Id));
		if (W) Name(C, InventionKey(Id), *W);
		for (int M : {MaterialA(Id), MaterialB(Id)})
		{
			if (M < 0) continue;
			C.Met |= uint64_t(1) << M;
			const uint16_t* MW = WordFor(From, MaterialKey(M));
			if (MW) Name(C, MaterialKey(M), *MW);
		}
	}

	// Whether a material is to be had around a camp.
	bool Present(const Camp& C, int Index) const
	{
		const Material& M = AllMaterials()[static_cast<size_t>(Index)];
		const double AbsLat = std::abs(C.Lat);
		switch (M.Where)
		{
		case Found::Anywhere: return true;
		case Found::Stone: return RegionHas(C.Lat, C.Lon, Index, M.Chance);
		case Found::Places: return InArea(C.Lat, C.Lon, M.Areas);
		case Found::Water: return Eco->WaterAt(C.Lat, C.Lon) > 0.4;
		case Found::Trees: return Eco->BestCover(C.Lat, C.Lon) > 0.3;
		case Found::WetTropics: return AbsLat < 25.0 && Eco->BestCover(C.Lat, C.Lon) > 0.5;
		case Found::Game: return C.SeenGame > 0.05f;
		case Found::ColdGame: return C.SeenGame > 0.05f && AbsLat > 35.0;
		case Found::Cold: return AbsLat > 55.0 - 15.0 * Eco->IceCover();
		case Found::Fire: return Knows(C.Known, 2);
		case Found::Coast:
		{
			for (int d = 0; d < 4; ++d)
			{
				double La = 0.0, Lo = 0.0;
				Offset(C.Lat, C.Lon, d * kPi / 2.0, 40.0, La, Lo);
				if (!Eco->IsLand(La, Lo)) return true;
			}
			return false;
		}
		}
		return false;
	}

	// Bands notice materials around them, now and then try working what they know in a new way,
	// and pick up what their neighbours make.
	void Invent(int Days)
	{
		const int Materials = static_cast<int>(AllMaterials().size());
		const int Workings = static_cast<int>(AllWorkings().size());
		std::vector<double> Knack;
		std::array<int, 64> MetList{};
		for (Camp& C : Camps)
		{
			if (C.Members.empty()) continue;
			for (int m = 0; m < Materials; ++m)
			{
				if (!((C.Met >> m) & 1u) && Present(C, m))
				{
					C.Met |= uint64_t(1) << m;
					Name(C, MaterialKey(m), static_cast<uint16_t>(Dice.Next()));
				}
			}
			int MetCount = 0;
			for (int m = 0; m < Materials; ++m)
			{
				if ((C.Met >> m) & 1u) MetList[static_cast<size_t>(MetCount++)] = m;
			}
			// The curious and the clever try more, and are likelier to be the one who gets it.
			Knack.assign(C.Members.size(), 0.0);
			double Sum = 0.0;
			for (size_t k = 0; k < C.Members.size(); ++k)
			{
				const Npc& P = Npcs[static_cast<size_t>(C.Members[k])];
				if (P.AgeYears() < 12.0) continue;
				const double Wits = Smarts(P);
				Knack[k] = Wits * Wits * P.Genes->Curiosity / 0.6;
				Sum += Knack[k];
			}
			// The first specialists: a big band with food put by can feed its most inventive member to
			// spend their days making tools instead of foraging.
			const double Feed = Days * 1.0; // A kg of stored food a day.
			if (C.Members.size() >= 20 && C.Store > Feed + 2.0f * C.Members.size() && Sum > 0.0)
			{
				const size_t Best = static_cast<size_t>(std::max_element(Knack.begin(), Knack.end()) - Knack.begin());
				Sum += Knack[Best] * 3.0;
				Knack[Best] *= 4.0;
				C.Store -= static_cast<float>(Feed);
				const Npc& Maker = Npcs[static_cast<size_t>(C.Members[Best])];
				if (!AnyToolmaker)
				{
					AnyToolmaker = true;
					AddEvent(PersonName(Maker.Name) + " becomes the first toolmaker: their band feeds them from its stores while they work");
					Remember(Maker, "became the first toolmaker, fed by their band from its stored food so they could spend their days making things");
				}
			}
			const double Tries = Sum * Settings.InventionTriesPerYear * Days / 365.0;
			int N = static_cast<int>(Tries);
			if (Dice.Chance(Tries - N)) ++N;
			for (int t = 0; t < N && MetCount > 0; ++t)
			{
				const int W = static_cast<int>(Dice.Next() % static_cast<uint64_t>(Workings));
				const int A = MetList[Dice.Next() % static_cast<uint64_t>(MetCount)];
				const int B = AllWorkings()[static_cast<size_t>(W)].NeedB < 0 ? -1 : MetList[Dice.Next() % static_cast<uint64_t>(MetCount)];
				const uint32_t Id = InventionId(W, A, B);
				if (InventionStrength(W, A, B, C.Known) <= 0.0f || HasInvention(C, Id)) continue;
				double Pick = Dice.Uniform() * Sum;
				size_t Who = 0;
				for (; Who + 1 < Knack.size(); ++Who)
				{
					if ((Pick -= Knack[Who]) < 0.0) break;
				}
				const Npc& Maker = Npcs[static_cast<size_t>(C.Members[Who])];
				if (const BeliefRecord* No = Forbids(C, Id))
				{
					Shun(C, Id, Maker, *No);
					continue;
				}
				MakeFirst(C, Id, Maker);
			}
			// Neighbours' things are copied more easily when their speech can be followed.
			if (C.Neighbour != 0)
			{
				const Camp& O = Camps[CampSlot(C.Neighbour)];
				const double Copy = OverDays(1.0 / ((Understand(C, O) ? 300.0 : 3000.0) * 365.0), Days);
				if (!O.Inventions.empty() && Dice.Chance(Copy))
				{
					const uint32_t Id = O.Inventions[Dice.Next() % O.Inventions.size()];
					if (InventionStrength(WorkingOf(Id), MaterialA(Id), MaterialB(Id), C.Known) > 0.0f && !Forbids(C, Id)) TakeUp(C, Id, O);
				}
			}
		}
	}



	// ---- Memory of places ----------------------------------------------------------------------

	// Everyone keeps the best-watered place they have lived in mind; the memory fades slowly, and
	// children on growing up take their mother's if it is better than their own.
	void RememberPlaces(int Days)
	{
		const float Fade = static_cast<float>(std::pow(0.9999, Days)); // Places: half forgotten in about 20 years.
		const float Heal = static_cast<float>(std::pow(0.99, Days));   // Grief: half gone in about 70 days.
		for (const Camp& C : Camps)
		{
			const float W = static_cast<float>(Eco->WaterAt(C.Lat, C.Lon));
			for (int i : C.Members)
			{
				Npc& P = Npcs[static_cast<size_t>(i)];
				P.RefugeWater *= Fade;
				P.Grief *= Heal;
				if (W > P.RefugeWater)
				{
					P.RefugeWater = W;
					P.RefugeLat = static_cast<float>(C.Lat);
					P.RefugeLon = static_cast<float>(C.Lon);
				}
				if (P.IsChild() && P.AgeYears() > 11.0)
				{
					auto It = std::lower_bound(Npcs.begin(), Npcs.end(), P.Mother, [](const Npc& N, uint32_t V) { return N.Id < V; });
					if (It != Npcs.end() && It->Id == P.Mother && It->RefugeWater > P.RefugeWater)
					{
						P.RefugeWater = It->RefugeWater;
						P.RefugeLat = It->RefugeLat;
						P.RefugeLon = It->RefugeLon;
					}
				}
			}
		}
	}

	// ---- Trust, reputation and leaders --------------------------------------------------------

	// Sums how much each person is trusted, lets the hungry resent whoever hoards, and finds
	// each band's most trusted adult.
	void WeighReputations()
	{
		// Npcs are sorted by id; searching a flat list of ids is far faster than the records themselves.
		std::vector<uint32_t> Ids(Npcs.size());
		for (size_t i = 0; i < Npcs.size(); ++i) Ids[i] = Npcs[i].Id;
		auto IndexOf = [&](uint32_t Id) -> long
		{
			auto It = std::lower_bound(Ids.begin(), Ids.end(), Id);
			return It != Ids.end() && *It == Id ? static_cast<long>(It - Ids.begin()) : -1;
		};
		// Finding who each bond points at is the slow part, so that runs on all cores; adding up stays
		// in order, so the sums come out the same however the work is split.
		std::vector<long> Target(Npcs.size() * Npc::kBonds, -1);
		InParallel(Npcs.size(), [&](size_t i)
		{
			for (int b = 0; b < Npc::kBonds; ++b)
				if (Npcs[i].BondWith[b] != 0) Target[i * Npc::kBonds + static_cast<size_t>(b)] = IndexOf(Npcs[i].BondWith[b]);
		});
		for (Npc& P : Npcs) P.Reputation = 0.0f;
		for (size_t i = 0; i < Npcs.size(); ++i)
			for (int b = 0; b < Npc::kBonds; ++b)
			{
				const long At = Target[i * Npc::kBonds + static_cast<size_t>(b)];
				if (At >= 0) Npcs[static_cast<size_t>(At)].Reputation += Npcs[i].Trust[b];
			}
		for (Camp& C : Camps)
		{
			int Hungriest = -1, Richest = -1, Leader = -1, Sitting = -1;
			for (int i : C.Members)
			{
				const Npc& P = Npcs[static_cast<size_t>(i)];
				if (Hungriest < 0 || P.Energy < Npcs[static_cast<size_t>(Hungriest)].Energy) Hungriest = i;
				if (Richest < 0 || P.CarriedKg > Npcs[static_cast<size_t>(Richest)].CarriedKg) Richest = i;
				if (P.AgeYears() >= 18.0 && (Leader < 0 || P.Reputation > Npcs[static_cast<size_t>(Leader)].Reputation)) Leader = i;
				if (P.Id == C.Leader) Sitting = i;
			}
			// A leader keeps the role until someone is clearly more trusted, or they lose most of it.
			if (Sitting >= 0 && Npcs[static_cast<size_t>(Sitting)].Reputation >= 1.0f &&
				Npcs[static_cast<size_t>(Leader)].Reputation < Npcs[static_cast<size_t>(Sitting)].Reputation + 0.5f)
			{
				Leader = Sitting;
			}
			// Going hungry while a camp mate sits on plenty is not forgotten.
			if (Hungriest >= 0 && Richest >= 0 && Hungriest != Richest && Npcs[static_cast<size_t>(Hungriest)].Energy < 0.25f &&
				Npcs[static_cast<size_t>(Richest)].CarriedKg > 4.0f)
			{
				Npcs[static_cast<size_t>(Hungriest)].Feel(Npcs[static_cast<size_t>(Richest)].Id, -0.1f);
			}
			C.Leader = Leader >= 0 && Npcs[static_cast<size_t>(Leader)].Reputation >= (Leader == Sitting ? 1.0f : 2.0f) ? Npcs[static_cast<size_t>(Leader)].Id : 0;
			C.LeaderStanding = C.Leader ? std::clamp(Npcs[static_cast<size_t>(Leader)].Reputation / 5.0f, 0.0f, 1.0f) : 0.0f;
			if (C.Leader && !Npcs[static_cast<size_t>(Leader)].Leads)
			{
				const Npc& L = Npcs[static_cast<size_t>(Leader)];
				if (!FirstLeader)
				{
					FirstLeader = L.Id;
					AddEvent(PersonName(L.Name) + " becomes the first leader: the person their band trusts most");
					Remember(L, "became the first leader anyone followed, because their band trusted them most" +
						Say(C, NameWord(L), {Coin(C, Lead), "lead"}, {Coin(C, Us), "us"}));
				}
				else if (Notables.count(L.Id))
				{
					Remember(L, "became the leader of their band");
				}
			}
		}
		for (Npc& P : Npcs) P.Leads = false;
		for (const Camp& C : Camps)
		{
			const long At = C.Leader ? IndexOf(C.Leader) : -1;
			if (At >= 0) Npcs[static_cast<size_t>(At)].Leads = true;
		}
	}

	// ---- Beliefs ----------------------------------------------------------------------------

	static constexpr size_t kMaxFaith = 3;
	// A remembered moment told in words, for a mind to dream from: how old they were, the need they felt
	// most, what they did and how it turned out against what they expected.
	static std::string EpisodeText(const Episode& E)
	{
		static const char* Feel[] = {"hungry", "thirsty", "tired", "afraid", "lonely"};
		int Most = -1;
		int Top = 40; // In hundredths: only a need felt strongly is named.
		for (int i = 0; i < 5; ++i)
			if (E.Cue[static_cast<size_t>(i)] > Top) Top = E.Cue[static_cast<size_t>(i)], Most = i;
		return "when you were " + std::to_string(static_cast<int>(E.AgeDays / 365.25)) + (Most >= 0 ? std::string(" and ") + Feel[Most] : std::string()) +
			", you chose to " + Lower(ActionName(E.Act)) + (E.Cue[15] > 50 ? " with strangers near" : "") + ", and it went " +
			(E.Value > 0.1f ? "far better than you hoped" : E.Value < -0.1f ? "far worse than you feared" : "much as you expected");
	}
	// The skill a mind means by its words: an exact name, else one ready to find that the words
	// name or are part of ("better pottery" -> pottery), else one already known; -1 if none.
	static int SkillMeant(const std::string& Words, const SkillSet& Known)
	{
		std::string W;
		for (char Ch : Words)
			if (std::isalnum(static_cast<unsigned char>(Ch)) || Ch == ' ' || Ch == '-') W += static_cast<char>(std::tolower(static_cast<unsigned char>(Ch)));
		if (W.size() < 3) return -1;
		int Best = -1;
		for (int Pass = 0; Pass < 3 && Best < 0; ++Pass)
			for (size_t k = 0; k < AllSkills().size() && Best < 0; ++k)
			{
				std::string N = AllSkills()[k].Name;
				for (char& Ch : N) Ch = static_cast<char>(std::tolower(static_cast<unsigned char>(Ch)));
				const bool Ready = CanDiscover(Known, static_cast<int>(k));
				if (Pass == 0 ? W == N : Pass == 1 ? Ready && (W.find(N) != std::string::npos || N.find(W) != std::string::npos)
							  : Knows(Known, static_cast<int>(k)) && (W.find(N) != std::string::npos || (W.size() >= 4 && N.find(W) != std::string::npos)))
					Best = static_cast<int>(k);
			}
		return Best;
	}
	static std::string Lower(std::string S)
	{
		if (!S.empty()) S[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(S[0])));
		return S;
	}
	static constexpr int kShellMaterial = 20; // Found on coasts, so it doubles as "by the sea".

	const BeliefRecord& BeliefOf(uint32_t Id) const { return BeliefLog[Id - 1]; }

	// A belief this band holds that forbids a material the invention uses, if any.
	const BeliefRecord* Forbids(const Camp& C, uint32_t InventionId) const
	{
		for (uint32_t F : C.Faith)
		{
			const BeliefRecord& B = BeliefOf(F);
			if (B.Claim != kForbidden || B.Subject < SubjectCount()) continue;
			const int M = B.Subject - SubjectCount();
			if (MaterialA(InventionId) == M || MaterialB(InventionId) == M) return &B;
		}
		return nullptr;
	}

	// Someone made something their band's beliefs forbid: the band won't have it, and they lose face.
	void Shun(const Camp& C, uint32_t Id, const Npc& Maker, const BeliefRecord& Why)
	{
		++Shunned;
		const bool First = InventionLog.find(Id) == InventionLog.end();
		if (!First) return;
		(void)C;
		Remember(Maker, "made " + InventionGloss(Id) + ", ahead of anyone, but the band would not have it: they believe that " +
			Lower(BeliefGloss(Why.Subject, Why.Claim, Why.Practice)) + ". The maker was shunned");
		if (Shunned == 1) AddEvent("First invention refused because of a belief: " + InventionGloss(Id));
	}

	// Whether a band could keep up a practice at all.
	bool CanPractise(const Camp& C, int Subject, int P) const
	{
		const Practice& Pr = BeliefPractices()[static_cast<size_t>(P)];
		if (Pr.AnimalsOnly && Subject != 6 && Subject != 7) return false;
		if (P == kMoonPractice && Subject != kMoonSubject) return false;
		if (Pr.NeedsSkill >= 0 && !Knows(C.Known, Pr.NeedsSkill)) return false;
		if (Pr.NeedsMaterial >= 0 && !((C.Met >> Pr.NeedsMaterial) & 1u)) return false;
		if (Pr.NeedsWorking >= 0)
		{
			bool Any = false;
			for (uint32_t Id : C.Inventions) Any = Any || WorkingOf(Id) == Pr.NeedsWorking;
			if (!Any) return false;
		}
		return true;
	}

	void AddBeliefEffects(Camp& C) const
	{
		C.Cohesion = 0.0f;
		SkillEffects Add;
		float* Fields[] = {&Add.Forage, &Add.Hunt, &Add.PredatorDeaths, &Add.ChildDeaths, &Add.Warmth, &Add.Travel, &Add.Land, &Add.Carry, &Add.Teaching};
		for (uint32_t F : C.Faith)
		{
			const Practice& Pr = BeliefPractices()[static_cast<size_t>(BeliefOf(F).Practice)];
			C.Cohesion += Pr.Cohesion;
			if (Pr.Effect == 4) *Fields[4] += Pr.Factor - 1.0f;
			else if (Pr.Effect >= 0) *Fields[Pr.Effect] *= Pr.Factor;
		}
		C.Cohesion = std::min(C.Cohesion, 1.0f);
		C.Effects.Add(Add);
	}

	// What a band facing hardship puts it down to: what struck it, or what is around it.
	int PickSubject(const Camp& C, double DeathShare)
	{
		const double R = Dice.Uniform();
		// Sky omens are blamed first: a sun hidden by ash, the moon eating the sun, a burning star.
		if (Eco->DisasterWinter() > 0.1 && R < 0.5) return 1;
		if (OmenDays > 0 && R < 0.5) return OmenSubject;
		if (DeathShare > 0.05 && R < 0.4) return 0;
		if (C.SeenDanger > 0.3f && R < 0.6) return 6;
		if (R < 0.85)
		{
			// Only what they live with: the cold away from the tropics, the sea on a coast.
			const int S = static_cast<int>(Dice.Next() % static_cast<uint64_t>(SubjectCount()));
			if (S == 9 && std::abs(C.Lat) < 35.0 && Eco->IceCover() < 0.5) return 1;
			if (S == 8 && !Present(C, kShellMaterial)) return 3;
			return S;
		}
		// Now and then something from the band's own world of materials.
		int Count = 0;
		std::array<int, 64> Met{};
		for (int m = 0; m < static_cast<int>(AllMaterials().size()); ++m)
		{
			if ((C.Met >> m) & 1u) Met[static_cast<size_t>(Count++)] = m;
		}
		return Count ? SubjectCount() + Met[Dice.Next() % static_cast<uint64_t>(Count)] : 1;
	}

	// A band takes up a belief, dropping its oldest one if it already holds three.
	static void Adopt(Camp& C, uint32_t Id)
	{
		if (std::find(C.Faith.begin(), C.Faith.end(), Id) != C.Faith.end()) return;
		if (C.Faith.size() >= kMaxFaith) C.Faith.erase(C.Faith.begin());
		C.Faith.push_back(Id);
	}

	uint32_t FoundBelief(const Camp& C, int Subject, int Claim, int Practice, uint32_t Parent, uint32_t Founder)
	{
		BeliefRecord B;
		B.Id = static_cast<uint32_t>(BeliefLog.size() + 1);
		B.Subject = Subject;
		B.Claim = Claim;
		B.Practice = Practice;
		B.Parent = Parent;
		B.Year = Eco->Years();
		B.Founder = Founder;
		B.CampId = C.Id;
		B.Lat = C.Lat;
		B.Lon = C.Lon;
		B.Word = static_cast<uint16_t>(Dice.Next());
		BeliefLog.push_back(B);
		return B.Id;
	}

	// Bands that can talk wonder about what happens to them, believe, and pass beliefs on.
	void Believe(int Days)
	{
		const int Claims = static_cast<int>(BeliefClaims().size());
		const int Practices = static_cast<int>(BeliefPractices().size());
		for (Camp& C : Camps)
		{
			if (C.Members.empty()) continue;
			const double DeathShare = static_cast<double>(C.DeathsLately) / static_cast<double>(C.Members.size());
			C.DeathsLately = 0;
			// Beliefs need words: only bands with spoken language make them.
			if (Knows(C.Known, 13))
			{
				const double Hardship = std::clamp(DeathShare * 10.0 + C.SeenDanger, 0.0, 1.0);
				double Knack = 0.0;
				for (int i : C.Members)
				{
					const Npc& P = Npcs[static_cast<size_t>(i)];
					if (P.AgeYears() >= 12.0) Knack += Smarts(P) * Smarts(P) * P.Genes->Curiosity / 0.6;
				}
				if (Dice.Chance(std::min(1.0, Knack * Settings.BeliefTriesPerYear * (1.0 + 3.0 * Hardship) * Days / 365.0)))
				{
					const int Subject = PickSubject(C, DeathShare);
					const int Claim = static_cast<int>(Dice.Next() % static_cast<uint64_t>(Claims));
					const int Practice = static_cast<int>(Dice.Next() % static_cast<uint64_t>(Practices));
					if (CanPractise(C, Subject, Practice))
					{
						// Usually the oldest adult is the one who explains; elders keep the stories.
						const Npc* Teller = nullptr;
						for (int i : C.Members)
						{
							const Npc& P = Npcs[static_cast<size_t>(i)];
							if (!Teller || P.AgeDays > Teller->AgeDays) Teller = &P;
						}
						const uint32_t Id = FoundBelief(C, Subject, Claim, Practice, 0, Teller->Id);
						Adopt(C, Id);
						const BeliefRecord& B = BeliefOf(Id);
						const std::string Gloss = BeliefGloss(Subject, Claim, Practice);
						if (BeliefLog.size() == 1) AddEvent("The first belief: " + Gloss + " (called \"" + SayWord(B.Word) + "\")");
						Remember(*Teller, "first taught that " + Lower(Gloss) + ", a belief their band called \"" + SayWord(B.Word) + "\"" +
							Say(C, {SubjectWord(C, Subject), SubjectName(Subject)}, {Coin(C, Teach), "teach"}, {B.Word, SayWord(B.Word)}));
					}
				}
			}
			// Without anything to keep it alive, a belief is now and then let go (about once in 2,000 years).
			if (!C.Faith.empty() && Dice.Chance(OverDays(1.0 / (2000.0 * 365.0), Days)))
			{
				C.Faith.erase(C.Faith.begin() + static_cast<std::ptrdiff_t>(Dice.Next() % C.Faith.size()));
			}
			// Neighbours' beliefs spread, more easily between bands that understand each other and
			// less into bands already held together by their own.
			if (C.Neighbour != 0)
			{
				const Camp& O = Camps[CampSlot(C.Neighbour)];
				const double Rate = 1.0 / ((Understand(C, O) ? 200.0 : 2000.0) * 365.0) * (1.0 - 0.5 * C.Cohesion);
				if (!O.Faith.empty() && Dice.Chance(OverDays(Rate, Days)))
				{
					const uint32_t Id = O.Faith[Dice.Next() % O.Faith.size()];
					if (CanPractise(C, BeliefOf(Id).Subject, BeliefOf(Id).Practice)) Adopt(C, Id);
				}
			}
		}
		NoteReligions();
	}

	// When a band splits off, the ones who leave sometimes change what they believe a little: a new sect.
	void MaybeSchism(Camp& New)
	{
		for (uint32_t& F : New.Faith)
		{
			if (!Dice.Chance(0.02)) continue;
			const BeliefRecord Old = BeliefOf(F);
			int Claim = Old.Claim, Practice = Old.Practice;
			if (Dice.Chance(0.5)) Claim = static_cast<int>(Dice.Next() % BeliefClaims().size());
			else Practice = static_cast<int>(Dice.Next() % BeliefPractices().size());
			if ((Claim == Old.Claim && Practice == Old.Practice) || !CanPractise(New, Old.Subject, Practice)) continue;
			F = FoundBelief(New, Old.Subject, Claim, Practice, Old.Id, 0);
			if (Old.Peak >= 10)
			{
				AddEvent("A schism: some of those who believe \"" + SayWord(Old.Word) + "\" break away, believing that " + Lower(BeliefGloss(Old.Subject, Claim, Practice)));
			}
		}
	}

	// Counts each belief's bands once a year, and notes beliefs that become religions.
	void NoteReligions()
	{
		const int Year = static_cast<int>(Eco->Years());
		if (Year == ReligionYear) return;
		ReligionYear = Year;
		std::vector<int> Bands(BeliefLog.size() + 1, 0);
		for (const Camp& C : Camps)
		{
			for (uint32_t F : C.Faith) Bands[F] += 1;
		}
		for (BeliefRecord& B : BeliefLog)
		{
			const int N = Bands[B.Id];
			B.Peak = std::max(B.Peak, N);
			if (B.NextMark < kReligionBands) B.NextMark = kReligionBands; // Saves from before the bar was raised.
			if (N >= B.NextMark)
			{
				AddEvent("The belief \"" + SayWord(B.Word) + "\" (" + BeliefGloss(B.Subject, B.Claim, B.Practice) + ") is now held by " + std::to_string(N) +
					" bands" + (B.NextMark == kReligionBands ? ": a religion is born" : ""));
				while (B.NextMark <= N) B.NextMark *= 10;
			}
		}
	}

	// A band makes something by itself.
	void MakeFirst(Camp& C, uint32_t Id, const Npc& Maker)
	{
		C.Inventions.insert(std::upper_bound(C.Inventions.begin(), C.Inventions.end(), Id), Id);
		const uint16_t Word = static_cast<uint16_t>(Dice.Next());
		Name(C, InventionKey(Id), Word);
		InventionRecord& R = InventionLog[Id];
		R.Times += 1;
		if (R.Times > 1) return;
		R.Id = Id;
		R.Year = Eco->Years();
		R.Inventor = Maker.Id;
		R.CampId = C.Id;
		R.Lat = C.Lat;
		R.Lon = C.Lon;
		R.Word = Word;
		const std::string Gloss = InventionGloss(Id);
		AddEvent("First invention of " + Gloss + ", called \"" + SayWord(Word) + "\" by its makers");
		Remember(Maker, "was the first ever to make " + Gloss + ", which their band called \"" + SayWord(Word) + "\"" +
			Say(C, NameWord(Maker), {Coin(C, Make), "make"}, {Word, Gloss}));
	}
	void NoteName(uint32_t Id, uint16_t Name) { KnownNames[Id] = Name; }
	static std::string PersonName(uint16_t Name)
	{
		std::string S = SayWord(Name);
		if (!S.empty()) S[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(S[0])));
		return S;
	}

	// Starts or adds to someone's story.
	void Remember(const Npc& P, const std::string& Deed)
	{
		Notable& N = Notables[P.Id];
		if (N.Id == 0)
		{
			N.Id = P.Id;
			N.Name = P.Name;
			NoteName(P.Id, P.Name);
			for (uint32_t Parent : {P.Mother, P.Father})
			{
				if (const Npc* Q = Find(Parent)) NoteName(Q->Id, Q->Name);
			}
			N.Mother = P.Mother;
			N.Father = P.Father;
			N.Female = P.Female;
			N.Kind = P.Kind;
			N.Generation = P.Generation;
			N.Brain = P.BrainSize();
			N.BornYear = Eco->Years() - P.AgeYears();
			if (!Camps.empty()) N.Speech = SayWord(Camps[CampSlot(P.Camp)].Words[0]);
		}
		char Head[96];
		std::snprintf(Head, sizeof(Head), "Year %.0f, aged %.0f, near %.0f, %.0f", Eco->Years(), P.AgeYears(), P.Lat, P.Lon);
		N.Deeds.push_back(Head + Station(P) + ": " + Deed);
		N.LastLat = P.Lat;
		N.LastLon = P.Lon;
	}

public:
	// How a person lives day to day: their home, food and clothes, from what their band knows and their station.
	std::string DailyLife(const Npc& P) const
	{
		if (Camps.empty()) return "";
		const Camp& C = Camps[CampSlot(P.Camp)];
		const SkillSet K = C.Known;
		auto H = [&](const char* Skill) { return Has(K, SkillNamed(Skill)); };
		const bool Rich = P.Status >= 2, Poor = P.Status == 0;
		const std::string Home = H("electricity") ? (Rich ? "a house with lights, running water and machines that cook and wash" : "a flat in a crowded block, with electric light")
			: H("factories") ? (Rich ? "a large brick house with servants" : "a cramped room in a smoky factory town")
			: H("cities") ? (Rich ? "a stone house around a courtyard" : Poor ? "a hut by your owner's fields" : "a mud-brick house in a crowded street")
			: H("villages") ? "a house of mud, wood and thatch in the village"
			: H("shelters") ? "a shelter of branches and hides that moves with the band" : "the open, by the fire";
		const std::string Food = H("fertilizers") ? (Rich ? "meat, fruit and food from far away every day" : "bread, rice, beans and some meat, bought in shops")
			: H("farming") ? (Rich ? "bread, meat, wine and fruit" : "porridge or flatbread, beans and greens, meat on feast days")
			: H("herding") ? "milk, cheese and meat from your herds" : H("fishing") ? "fish, nuts, roots and what the hunters bring" : "roots, seeds, fruit and what the hunters bring";
		const std::string Clothes = H("factories") ? (Rich ? "fine clothes made in factories" : "cheap cotton clothes")
			: H("weaving") ? (Rich ? "dyed wool and linen" : "rough wool or linen") : H("sewn clothing") ? "sewn hides and furs" : H("hide clothing") ? "hides tied on" : "little at all";
		return "You live in " + Home + ", eat " + Food + ", and wear " + Clothes + ". ";
	}

private:
public:
	// Grown height in cm, from diet and care: tall foragers, shorter early farmers, then taller again
	// with plenty, medicine and a comfortable station (women about 12 cm shorter).
	double HeightCm(const Npc& P) const
	{
		if (Camps.empty()) return 0.0;
		const SkillSet K = Camps[CampSlot(P.Camp)].Known;
		auto H = [&](const char* Skill) { return Has(K, SkillNamed(Skill)); };
		double Cm = H("fertilizers") ? 174.0 : H("farming") ? (H("medicine") ? 167.0 : 164.0) : 170.0;
		if (H("antibiotics")) Cm += 3.0;
		Cm += P.Status >= 2 ? 4.0 : P.Status == 0 ? -4.0 : 0.0;
		Cm -= P.Female ? 12.0 : 0.0;
		Cm += (PersonDraw(P.Id, 6) - 0.5) * 16.0;
		const double Age = P.AgeYears();
		return Age >= 18.0 ? Cm : Cm * std::max(0.3, Age / 18.0);
	}
	// Whether they have been vaccinated: most, where the band knows vaccines.
	bool Vaccinated(const Npc& P) const
	{
		return !Camps.empty() && Has(Camps[CampSlot(P.Camp)].Known, SkillNamed("vaccines")) && PersonDraw(P.Id, 7) < (P.Status == 0 ? 0.4 : 0.85);
	}
	// Mean grown (18+) height in cm, and share vaccinated, across the world.
	double MeanAdultHeight() const
	{
		double Sum = 0.0; long long N = 0;
		for (const Npc& P : Npcs)
			if (P.AgeYears() >= 18.0) Sum += HeightCm(P), ++N;
		return N ? Sum / static_cast<double>(N) : 0.0;
	}
	double VaccinatedShare() const
	{
		long long N = 0;
		for (const Npc& P : Npcs) N += Vaccinated(P);
		return Npcs.empty() ? 0.0 : static_cast<double>(N) / static_cast<double>(Npcs.size());
	}
private:
	// ", a farmer of humble birth" and the like, for people in a state; empty otherwise.
	std::string Station(const Npc& P) const
	{
		if (Camps.empty() || !Camps[CampSlot(P.Camp)].State) return "";
		const int J = JobOf(P);
		static const char* Born[4] = {" born enslaved", " of humble birth", " from a comfortable family", " of a great family"};
		const std::string What = JobName(J);
		return ", " + std::string(std::strchr("aeiou", What[0]) ? "an " : "a ") + What + Born[std::min<int>(P.Status, 3)];
	}

	void Discover(Npc& P, int Skill)
	{
		P.LearnSkill(Skill);
		if (!Knows(KnownNow, Skill))
		{
			const std::string Name = AllSkills()[Skill].Name;
			const std::string By = Station(P).empty() ? std::string() : ", by " + PersonName(P.Name) + Station(P);
			AddEvent(Knows(EverKnown, Skill) ? (By.empty() ? "Someone" : PersonName(P.Name) + Station(P)) + " rediscovers " + Name : "First discovery of " + Name + By);
			Remember(P, (Knows(EverKnown, Skill) ? "rediscovered " : "was the first ever to discover ") + Name);
			if (!Knows(EverKnown, Skill)) RecordDiscovery(P, Name);
			KnownNow |= SkillSet(1) << Skill;
			EverKnown |= SkillSet(1) << Skill;
		}
	}

	// A first-ever find by someone in a state that writes goes into the world's library; a state
	// whose people make three becomes known for its school of thinkers.
	void RecordDiscovery(const Npc& P, const std::string& What)
	{
		static const int Script = SkillNamed("writing");
		const Camp& C = Camps[CampSlot(P.Camp)];
		Polity* S = C.State ? StateById(C.State) : nullptr;
		if (!S || !Has(S->Known, Script)) return;
		Writing Piece;
		Piece.Year = Eco->Years(), Piece.Author = PersonName(P.Name), Piece.Place = StateName(*S), Piece.Kind = "discovery";
		Piece.Text = "Wrote down how to know " + What + ", the first anyone ever found it.";
		Library.push_back(Piece);
		if (++S->Discoveries == 3 && S->City)
			AddEvent("The thinkers of " + PersonName(S->City) + " in " + StateName(*S) + " are a school of their own: three first discoveries, the latest " + What);
	}

	// Each word changes about once in 5,000 years, and bands within reach borrow a word about every
	// 500 years, so neighbours keep understanding each other while cut-off bands drift apart.
	void DriftLanguages(int Days)
	{
		const double Change = OverDays(1.0 / (5000.0 * 365.0), Days);
		const double Borrow = OverDays(1.0 / (500.0 * 365.0), Days);
		for (Camp& C : Camps)
		{
			for (uint16_t& W : C.Words)
			{
				if (Dice.Chance(Change)) W = static_cast<uint16_t>(Dice.Next());
			}
			for (auto& Entry : C.Lexicon)
			{
				if (Dice.Chance(Change)) Entry.second = static_cast<uint16_t>(Dice.Next());
			}
			if (C.Neighbour != 0 && Dice.Chance(Borrow))
			{
				const int w = static_cast<int>(Dice.Next() % kWords);
				C.Words[w] = Camps[CampSlot(C.Neighbour)].Words[w];
			}
		}
		const int Year = static_cast<int>(Eco->Years());
		if (Year != LanguageYear)
		{
			LanguageYear = Year;
			const int N = Languages();
			if (N >= NextLanguageMark)
			{
				AddEvent("The people now speak " + std::to_string(N) + " languages that can't understand each other");
				while (NextLanguageMark <= N) NextLanguageMark *= 2;
			}
		}
	}

	// Notes skills nobody alive knows any more.
	void NoteSkills()
	{
		NoteWater(nullptr);
		SkillSet Now = 0;
		for (const Npc& P : Npcs)
		{
			Now |= P.Skills;
		}
		const SkillSet Lost = KnownNow & ~Now;
		for (int k = 0; k < static_cast<int>(AllSkills().size()); ++k)
		{
			if (Knows(Lost, k))
			{
				AddEvent(std::string(AllSkills()[k].Name) + " is forgotten: nobody alive knows it");
				// The wait to find it again starts now (see LearnSkills).
				if (static_cast<size_t>(k) < Findable.size()) Findable[static_cast<size_t>(k)] = Eco->Years();
			}
		}
		KnownNow = Now;
		// What other kinds of human were born knowing counts as known too, or what builds on it never becomes findable.
		EverKnown |= Now;
	}

	// Energy a day beyond the basics: a bigger brain costs more (a smaller one saves a little), and
	// the cold costs more far from the tropics in winter, unless fire, clothing and shelter keep it out.
	float ExtraBurn(const Npc& P) const
	{
		const double Far = std::clamp((std::abs(P.Lat) - 30.0) / 30.0, 0.0, 1.0);
		const double Cold = Far * (0.5 + 0.5 * (1.0 - Eco->GrowingSeason(P.Lat)));
		const float Warmth = Camps[CampSlot(P.Camp)].Effects.Warmth;
		const HomininKind& K = OtherKinds()[P.Kind];
		return 0.0015f * static_cast<float>(P.BrainSize() - kBrainHidden) + static_cast<float>(0.12 * Cold) * (1.0f - Warmth) * (1.0f - K.ColdHardy) + K.Appetite;
	}

	// How good an NPC feels right now; learning tries to make this go up.
	static float WellbeingOf(const Npc& P)
	{
		const float Hunger = 1.0f - P.Energy;
		const float Thirst = 1.0f - P.Water;
		// Food in hand counts too: it is tomorrow's meal, which lets effort that pays off later be learned.
		return -(Hunger * Hunger + Thirst * Thirst + 0.5f * P.Fatigue * P.Fatigue + 0.5f * P.Fear + 0.3f * P.Loneliness + 0.3f * P.Grief) +
			(P.Health - 1.0f) + 0.04f * std::min(P.CarriedKg, 10.0f);
	}

	// Strengthens choices that made the day better than usual and weakens ones that made it worse.
	// How the neuromodulators tilt each choice; all zero at resting levels.
	static float ModulatorBias(const Npc& P, int Act)
	{
		switch (static_cast<Action>(Act))
		{
		case Action::Rest: return 0.8f * (0.5f - P.Dopamine);           // Low dopamine: no drive to do anything.
		case Action::Hide: return 0.8f * (P.Cortisol - 0.5f) + 0.4f * (0.5f - P.Serotonin); // Stress and low mood.
		case Action::ShareFood: return 0.6f * (P.Oxytocin - 0.5f) + 0.4f * (P.Serotonin - 0.5f);
		case Action::Socialize: return 0.8f * (P.Oxytocin - 0.5f);
		case Action::Explore: return 0.6f * (P.Dopamine - 0.5f) + RiskTaking(P);
		default: return 0.0f;
		}
	}
	// Plasticity over a life: a child's brain, still overgrown with synapses, learns fastest; it slows to
	// adult pace by 25 and fades in old age.
public:
	static float AgeGain(double Age) { return static_cast<float>(Age < 12.0 ? 1.5 : Age < 25.0 ? 1.5 - 0.5 * (Age - 12.0) / 13.0 : Age < 60.0 ? 1.0 : std::max(0.4, 1.0 - (Age - 60.0) / 25.0)); }
	// Before myelin wraps its nerves (into the early twenties), a young brain's signals are noisier, so its choices wander more.
	static float Unmyelinated(const Npc& P) { return P.AgeYears() < 20.0 ? 1.0f + static_cast<float>((20.0 - P.AgeYears()) / 20.0) : 1.0f; }
private:
	// Arousal sharpens choices (an alert mind picks its best idea), drowsiness blurs them.
	static float ArousalTemperature(const Npc& P) { return (1.0f - 0.4f * (P.Noradrenaline - 0.5f)) * (1.0f + P.Drink); } // Drink blurs them too.

	// After each lesson, the neuromodulators drift toward what the day called for.
	static void Modulate(Npc& P, int Chosen, float Advantage, int Days)
	{
		auto Toward = [Days](float& Level, float Target, float PerDay) { Level += (std::clamp(Target, 0.0f, 1.0f) - Level) * (1.0f - std::pow(1.0f - PerDay, static_cast<float>(Days))); };
		const float Stress = (1.0f - P.Energy) * (1.0f - P.Energy) + (1.0f - P.Water) * (1.0f - P.Water) + P.Fear + 0.5f * P.Grief;
		const bool Warm = Chosen == static_cast<int>(Action::Socialize) || Chosen == static_cast<int>(Action::ShareFood) || P.Spouse;
		// Depression flattens the dopamine response, as does craving a drink once dependent; trauma keeps stress and arousal high.
		float Sober = 1.0f;
		for (float Dose : P.Dose) Sober = std::min(Sober, Dose < 0.05f ? 1.0f : 0.0f);
		const float Flat = (P.Conditions & Depression ? 0.15f : 0.0f) + ((P.Conditions & AlcoholAddiction) && P.Drink < 0.05f ? 0.1f : 0.0f) + ((P.Conditions & DrugAddiction) && Sober > 0.0f ? 0.1f : 0.0f);
		const float Alarm = P.Conditions & Ptsd ? 0.2f : 0.0f;
		Toward(P.Dopamine, 0.5f - Flat + 0.5f * std::tanh(2.0f * Advantage), 0.02f);
		Toward(P.Serotonin, 0.5f + 0.5f * std::tanh(2.0f * (P.Wellbeing + 0.25f)), 0.01f);
		Toward(P.Cortisol, 0.3f + Alarm + Stress, 0.1f);
		Toward(P.Noradrenaline, 0.3f + Alarm + P.Fear + 2.0f * std::abs(Advantage), 0.5f);
		Toward(P.Oxytocin, 0.45f + (Warm ? 0.25f : 0.0f) - 0.3f * P.Loneliness, 0.05f);
	}

	// How alike a remembered scene is to now (cosine of the senses).
	static float Likeness(const Episode& E, const std::array<float, kBrainInputs>& In)
	{
		float Dot = 0.0f, A = 0.0f, B = 0.0f;
		for (int i = 0; i < kBrainInputs; ++i) Dot += E.Cue[i] * In[i], A += float(E.Cue[i]) * E.Cue[i], B += In[i] * In[i];
		return Dot / std::sqrt(std::max(1e-9f, A * B));
	}
	// A scene much like a remembered one brings it back, pulling toward what went well then and away from what went badly.
	static std::array<float, kBrainActions> Recalled(const Npc& P, const std::array<float, kBrainInputs>& In)
	{
		std::array<float, kBrainActions> Pull{};
		for (const Episode& E : P.Episodes)
		{
			const float L = Likeness(E, In);
			if (L > 0.95f) Pull[E.Act] += std::clamp(E.Value, -1.0f, 1.0f) * std::min(E.Strength, 2.0f) * (L - 0.95f) * 20.0f;
		}
		return Pull;
	}
	// How many recent acts can be held in mind at once: about seven, fewer in a small, stressed or very old brain.
	static int WorkingSpan(const Npc& P)
	{
		return std::clamp(3 + P.BrainSize() / 8 - (P.Cortisol > 0.7f ? 1 : 0) - (P.AgeYears() > 75.0 ? 1 : 0) - (P.Conditions & Dementia ? 2 : 0), 2, 9);
	}
	// Writes the moment into memory if it moved them more than their faintest memory; fear and arousal write deeper.
	static void Remember(Npc& P, int Chosen, float Advantage, int Days)
	{
		for (Episode& E : P.Episodes) E.Strength *= std::pow(P.Conditions & Dementia ? 0.99f : 0.998f, static_cast<float>(Days)); // Dementia wipes memories fast.
		const float Feeling = std::abs(Advantage) * (0.5f + P.Noradrenaline) * (1.0f + 2.0f * std::max(0.0f, P.Cortisol - 0.6f));
		Episode* Slot = nullptr;
		if (Feeling <= 0.05f) {}
		else if (P.Episodes.size() < kEpisodes) Slot = &P.Episodes.emplace_back();
		else
		{
			Slot = &*std::min_element(P.Episodes.begin(), P.Episodes.end(), [](const Episode& A, const Episode& B) { return A.Strength < B.Strength; });
			if (Slot->Strength >= Feeling) Slot = nullptr;
		}
		// A terrifying blow may leave trauma behind; some are more resilient than others.
		if (Feeling > 1.5f && Advantage < -0.8f && P.Cortisol > 0.6f && PersonDraw(P.Id, 10) < 0.3) P.Conditions |= Ptsd;
		if (Slot)
		{
			*Slot = Episode{P.AgeDays, static_cast<int8_t>(Chosen), Advantage, Feeling, 0, {}};
			for (int i = 0; i < kBrainInputs; ++i) Slot->Cue[i] = static_cast<int8_t>(std::clamp(std::lround(P.LastInputs[i] * 100.0f), -127L, 127L));
		}
		const int Span = WorkingSpan(P);
		for (int k = std::min(P.HeldCount, Span - 1); k > 0; --k) P.Held[k] = P.Held[k - 1];
		P.Held[0] = static_cast<int8_t>(Chosen), P.HeldCount = std::min(P.HeldCount + 1, Span);
	}
	// Asleep, the strongest memory is replayed and its lesson learned again, which also deepens it.
	static void Replay(Npc& P, float Rate)
	{
		if (P.Episodes.empty()) return;
		Episode& E = *std::max_element(P.Episodes.begin(), P.Episodes.end(), [](const Episode& A, const Episode& B) { return A.Strength / (1 + A.Replays) < B.Strength / (1 + B.Replays); });
		std::array<float, kBrainInputs> In{};
		for (int i = 0; i < kBrainInputs; ++i) In[i] = E.Cue[i] / 100.0f;
		std::vector<float> H;
		const std::array<float, kBrainActions> Chances = Respond(P, In, -1, 0.0f, &H);
		const float Push = 0.3f * Rate * E.Value;
		for (int a = 0; a < kBrainActions; ++a)
		{
			const float D = Push * ((a == E.Act ? 1.0f : 0.0f) - Chances[a]);
			for (int h = 0; h < P.BrainSize(); ++h)
			{
				float& W = P.LearnedW2[h * kBrainActions + a];
				W = std::clamp(W + D * H[h], -4.0f, 4.0f);
			}
		}
		ScaleSynapses(P);
		E.Strength = std::min(E.Strength * 1.1f, 4.0f), ++E.Replays;
	}

	static bool Silenced(const Npc& P, int h) { return h < 32 && ((P.Lesions >> h) & 1u); }
	static bool Epileptic(const Npc& P) { return (P.Conditions & Epilepsy) || PersonDraw(P.Id, 9) < 0.007; } // About 0.7% are born with it.
	static void Lesion(Npc& P, Rng& R) { P.Lesions |= 1u << (R.Next() % static_cast<uint64_t>(std::min(32, P.BrainSize()))); }
	// A blow to the head may hurt the brain, silence a neuron, and later bring seizures.
	static void HeadInjury(Npc& P, Rng& R)
	{
		if (!R.Chance(0.1)) return;
		P.Conditions |= BrainInjury;
		Lesion(P, R);
		if (R.Chance(0.05)) P.Conditions |= Epilepsy;
	}
	// Seizures, moods that sink into depression, dementia in old age, and drinking where there is grain or fruit to ferment.
	void BrainHealth(Npc& P, const Camp& C, int Days, Rng& R) const
	{
		static const int Farming = SkillNamed("farming"), Medicine = SkillNamed("medicine");
		const float D = static_cast<float>(Days);
		if (Epileptic(P) && R.Chance(OverDays(Has(C.Known, Medicine) ? 0.001 : 0.003, Days)))
			++P.Seizures, P.Health -= 0.02f, P.Noradrenaline = 1.0f, P.Fatigue = 1.0f;
		P.LowMoodDays = static_cast<uint16_t>(P.Serotonin < 0.3f ? std::min(60000, P.LowMoodDays + Days) : std::max(0, P.LowMoodDays - 2 * Days));
		if (P.LowMoodDays >= 180 && PersonDraw(P.Id, 16) < 0.2) P.Conditions |= Depression; // Only those with an inborn vulnerability (stress meets diathesis).
		else if (P.Serotonin > 0.45f) P.Conditions &= static_cast<uint16_t>(~Depression);
		if ((P.Conditions & Ptsd) && R.Chance(OverDays(0.0005, Days))) P.Conditions &= static_cast<uint16_t>(~Ptsd); // Trauma can heal.
		const double Age = P.AgeYears();
		if (Age > 65.0 && R.Chance(OverDays(0.01 / 365.0 * std::pow(2.0, (Age - 70.0) / 5.0), Days))) P.Conditions |= Dementia; // Doubling every five years.
		if ((P.Conditions & Dementia) && R.Chance(OverDays(1.0 / 365.0, Days))) Lesion(P, R);
		P.Drink *= std::pow(0.5f, D);
		P.Tolerance *= std::pow(0.999f, D);
		if (Age >= 14.0 && P.LastAction == static_cast<int>(Action::Socialize) && Has(C.Known, Farming) && R.Chance(0.1 + 0.4 * PersonDraw(P.Id, 11)))
		{
			P.Drink = std::min(1.0f, P.Drink + 0.3f);
			P.Dopamine = std::min(1.0f, P.Dopamine + 0.1f * (1.0f - P.Tolerance));
			P.Tolerance = std::min(1.0f, P.Tolerance + 0.03f * static_cast<float>(0.5 + PersonDraw(P.Id, 11)));
		}
		if (P.Tolerance > 0.6f) P.Conditions |= AlcoholAddiction;
		else if (P.Tolerance < 0.2f) P.Conditions &= static_cast<uint16_t>(~AlcoholAddiction);
		if (P.Conditions & AlcoholAddiction) P.Health -= 0.0003f * D;
		TakeDrugs(P, C, Days, R);
		// Song and dance around the fire: making music together releases oxytocin and dopamine and calms stress.
		if (Music(C) && P.LastAction == static_cast<int>(Action::Socialize))
		{
			const float K = static_cast<float>(OverDays(0.05, Days));
			P.Oxytocin += (1.0f - P.Oxytocin) * K, P.Dopamine += (1.0f - P.Dopamine) * 0.4f * K, P.Cortisol -= P.Cortisol * 0.4f * K;
		}
	}
	static bool Music(const Camp& C)
	{
		static const int Art = SkillNamed("art and ornaments");
		return Has(C.Known, Art);
	}

	// Where each drug grew before ships carried them everywhere: tobacco in the Americas, coffee in Ethiopia and Yemen
	// and tea in China, the opium poppy around the Mediterranean and West Asia, cannabis in Central and South Asia.
public:
	static bool DrugGrowsAt(int K, double Lat, double Lon)
	{
		switch (K)
		{
		case 0: return RegionOf(Lat, Lon) == 4;
		case 1: return (Lat > 5.0 && Lat < 20.0 && Lon > 35.0 && Lon < 50.0) || (Lat > 20.0 && Lat < 35.0 && Lon > 95.0 && Lon < 122.0);
		case 2: return Lat > 30.0 && Lat < 45.0 && Lon > 0.0 && Lon < 50.0;
		default: return Lat > 20.0 && Lat < 45.0 && Lon > 60.0 && Lon < 100.0;
		}
	}
private:
	// Farming bands grow the drug of their land, or any once sailing ships trade them; some people never take to a drug.
	// Each lifts dopamine less as tolerance builds; heavy tolerance is addiction, and craving when sober.
	void TakeDrugs(Npc& P, const Camp& C, int Days, Rng& R) const
	{
		static const int Farming = SkillNamed("farming"), Ships = SkillNamed("sailing ships"), Factories = SkillNamed("factories");
		const float D = static_cast<float>(Days);
		bool Hooked = false;
		for (int K = 0; K < kDrugs; ++K)
		{
			P.Dose[K] *= std::pow(0.3f, D);
			P.Hooked[K] *= std::pow(0.999f, D);
			const double Liking = PersonDraw(P.Id, 20 + static_cast<uint64_t>(K));
			const bool Habit = K < 2; // Tobacco and caffeine are daily habits; opium and cannabis come with rest or company.
			const bool Moment = Habit || P.LastAction == static_cast<int>(Action::Rest) || P.LastAction == static_cast<int>(Action::Socialize);
			if (P.AgeYears() >= 14.0 && Liking < (Habit ? 0.4 : 0.15) && Moment && Has(C.Known, Farming) && (Has(C.Known, Ships) || DrugGrowsAt(K, C.Lat, C.Lon)) &&
				R.Chance(Habit ? 0.8 : 0.2))
			{
				const float Lift = (1.0f - P.Hooked[K]) * (K == 2 ? (Has(C.Known, Factories) ? 0.45f : 0.3f) : K == 3 ? 0.1f : 0.05f); // Refined opioids hit hardest.
				P.Dose[K] = 1.0f;
				P.Dopamine = std::min(1.0f, P.Dopamine + Lift);
				P.Hooked[K] = std::min(1.0f, P.Hooked[K] + (K == 0 ? 0.03f : K == 2 ? 0.05f : 0.01f));
				if (K == 0) P.Noradrenaline = std::min(1.0f, P.Noradrenaline + 0.05f), P.Health -= 0.0002f * D; // Nicotine alerts; smoke harms the lungs.
				if (K == 1) P.Fatigue = std::max(0.0f, P.Fatigue - 0.1f), P.Noradrenaline = std::min(1.0f, P.Noradrenaline + 0.05f);
				if (K == 2) { P.Fear *= 0.5f, P.Cortisol *= 0.8f; if (P.Hooked[K] > 0.6f && R.Chance(0.002)) P.Health -= 0.5f; } // Numbs fear and pain; an overdose can kill.
				if (K == 3) P.Cortisol *= 0.9f, P.Noradrenaline *= 0.9f;
			}
			Hooked = Hooked || P.Hooked[K] > (K == 1 ? 0.95f : 0.6f); // Caffeine dependence is mild and counts only when extreme.
		}
		if (Hooked) P.Conditions |= DrugAddiction;
		else if (*std::max_element(P.Hooked.begin(), P.Hooked.end()) < 0.2f) P.Conditions &= static_cast<uint16_t>(~DrugAddiction);
	}

	static void Learn(Npc& P, int Chosen, float Reward, int Days = 1)
	{
		const float Advantage = Reward - P.RewardBaseline;
		P.LastRpe = Advantage;
		P.RewardBaseline = P.RewardBaseline * 0.95f + Reward * 0.05f;
		// Dopamine opens the gate to learning; stress well above normal closes it.
		const float Gate = (0.5f + P.Dopamine) * (1.0f - 1.5f * std::max(0.0f, P.Cortisol - 0.6f));
		Modulate(P, Chosen, Advantage, Days);
		const double Age = P.AgeYears();
		// A month-long step holds many days of lessons; sqrt keeps the larger step stable.
		const float Rate = P.Genes->LearningRate * Advantage / P.Genes->Curiosity * Gate * AgeGain(Age) * (P.Conditions & Dementia ? 0.5f : 1.0f) * std::sqrt(static_cast<float>(Days));
		const bool Pruning = Age >= 12.0 && Age < 25.0; // Adolescence: weak, unused synapses are cut away.
		const float Habit = 0.005f * P.Genes->LearningRate * AgeGain(Age); // Hebbian: what is done together is wired together, rewarded or not.
		for (int a = 0; a < kBrainActions; ++a)
		{
			const float Push = Rate * ((a == Chosen ? 1.0f : 0.0f) - P.LastChoice[a]);
			for (int h = 0; h < P.BrainSize(); ++h)
			{
				// Lessons fade unless they keep being confirmed.
				float& W = P.LearnedW2[h * kBrainActions + a];
				W = std::clamp(W * 0.9995f + (Push + (a == Chosen ? Habit : 0.0f)) * P.LastHidden[h], -4.0f, 4.0f);
				if (Pruning && std::abs(W) < 0.005f) W = 0.0f;
			}
			P.LearnedB2[a] = std::clamp(P.LearnedB2[a] * 0.9995f + Push, -4.0f, 4.0f);
		}
		ScaleSynapses(P);
		Remember(P, Chosen, Advantage, Days);
		if (Chosen == static_cast<int>(Action::Rest)) Replay(P, P.Genes->LearningRate / P.Genes->Curiosity * AgeGain(Age));
	}

	// Synaptic scaling: the total learned pull towards any one action stays bounded, so no habit can outvote
	// the inborn drives; without it, brains froze into foraging even when parched or starving.
	static void ScaleSynapses(Npc& P)
	{
		constexpr float kMaxLearnedPull = 4.0f;
		for (int a = 0; a < kBrainActions; ++a)
		{
			float Pull = std::abs(P.LearnedB2[a]);
			for (int h = 0; h < P.BrainSize(); ++h) Pull += std::abs(P.LearnedW2[h * kBrainActions + a]);
			if (Pull <= kMaxLearnedPull) continue;
			const float K = kMaxLearnedPull / Pull;
			P.LearnedB2[a] *= K;
			for (int h = 0; h < P.BrainSize(); ++h) P.LearnedW2[h * kBrainActions + a] *= K;
		}
	}

	static void Blend(Npc& Learner, const Npc& Teacher, float Amount)
	{
		// Only neurons both have can be copied.
		for (size_t k = 0; k < std::min(Learner.LearnedW2.size(), Teacher.LearnedW2.size()); ++k)
		{
			Learner.LearnedW2[k] += (Teacher.LearnedW2[k] - Learner.LearnedW2[k]) * Amount;
		}
		for (size_t k = 0; k < Learner.LearnedB2.size(); ++k)
		{
			Learner.LearnedB2[k] += (Teacher.LearnedB2[k] - Learner.LearnedB2[k]) * Amount;
		}
		Learner.HuntSkill += (std::max(Learner.HuntSkill, Teacher.HuntSkill) - Learner.HuntSkill) * Amount;
		Learner.ForageSkill += (std::max(Learner.ForageSkill, Teacher.ForageSkill) - Learner.ForageSkill) * Amount;
	}

	// Sometimes copies the habits of an older camp mate who is doing better.
	void Imitate(size_t Index, int Days = 1) { Imitate(Index, Days, Dice); }
	// Copies only from camp mates, so camps can imitate side by side.
	void Imitate(size_t Index, int Days, Rng& R)
	{
		Npc& P = Npcs[Index];
		if (P.IsChild() || !R.Chance(OverDays(P.Genes->Imitation, Days)))
		{
			return;
		}
		const std::vector<int>& Mates = Camps[CampSlot(P.Camp)].Members;
		int Best = -1;
		for (int Try = 0; Try < 5 && !Mates.empty(); ++Try)
		{
			const int j = Mates[static_cast<size_t>(R.Next() % Mates.size())];
			const Npc& Q = Npcs[j];
			if (j != static_cast<int>(Index) && Q.AgeDays > P.AgeDays && Q.Wellbeing > P.Wellbeing &&
				(Best < 0 || Q.Wellbeing > Npcs[Best].Wellbeing))
			{
				Best = j;
			}
		}
		if (Best >= 0)
		{
			Blend(P, Npcs[Best], 0.1f);
		}
	}

	void BirthsAndDeaths(int Days = 1)
	{
		std::vector<Npc> Born;
		for (Npc& P : Npcs)
		{
			if (P.PregnantDays >= 270.0)
			{
				Npc Baby;
				Baby.Id = NextId++;
				Baby.Mother = P.Id;
				Baby.Father = P.BabyFather;
				Baby.Kind = P.Kind; // Raised in its mother's band, as one of her people.
				Baby.OtherShare = 0.5f * (P.OtherShare + P.BabyFatherShare);
				Baby.Female = Dice.Chance(0.5);
				Baby.Camp = P.Camp;
				Baby.Lat = P.Lat;
				Baby.Lon = P.Lon;
				Baby.OffsetLat = P.OffsetLat + static_cast<float>(Dice.Range(-0.005, 0.005));
				Baby.OffsetLon = P.OffsetLon + static_cast<float>(Dice.Range(-0.005, 0.005));
				const Genome& Dad = P.BabyFatherGenes ? *P.BabyFatherGenes : *P.Genes;
				Baby.Genes = std::make_shared<const Genome>(Cross(*P.Genes, Dad));
				Baby.FitBrain();
				Baby.Energy = 0.8f;
				Baby.Water = 0.8f;
				Baby.HuntSkill = 0.1f;
				Baby.ForageSkill = 0.3f;
				Baby.Heading = static_cast<float>(Dice.Range(0.0, 6.283185307179586));
				Baby.Name = static_cast<uint16_t>(Dice.Next());
				// A newborn starts out trusting its mother, and she it.
				Baby.Feel(P.Id, 0.5f);
				P.Feel(Baby.Id, 0.5f);
				int FatherGeneration = 0;
				if (const Npc* Father = Find(P.BabyFather))
				{
					FatherGeneration = Father->Generation;
				}
				Baby.Generation = std::max(P.Generation, FatherGeneration) + 1;
				Baby.Status = P.Status; // Born into the mother's station.
				Baby.Line = P.Line ? P.Line : P.Name;
				for (int i : Camps[CampSlot(P.Camp)].Members) // The father's line, if he lives in her band.
					if (const Npc& F = Npcs[static_cast<size_t>(i)]; F.Id == P.BabyFather)
						Baby.Line = F.Line ? F.Line : F.Name, Baby.Status = std::max(Baby.Status, F.Status);
				P.PregnantDays = -1.0;
				P.LastBirthDay = Eco->Day();
				P.BabyFatherGenes.reset();
				P.Children += 1;
				for (uint32_t Parent : {Baby.Mother, Baby.Father})
				{
					auto It = Notables.find(Parent);
					if (It == Notables.end()) continue;
					It->second.Children.push_back(Baby.Id);
					const uint32_t Other = Parent == Baby.Mother ? Baby.Father : Baby.Mother;
					NoteName(Baby.Id, Baby.Name);
					if (const Npc* O = Find(Other)) NoteName(O->Id, O->Name);
					std::vector<uint32_t>& Pa = It->second.Partners;
					if (Other && std::find(Pa.begin(), Pa.end(), Other) == Pa.end()) Pa.push_back(Other);
				}
				if (Baby.BrainSize() > RecordBrain)
				{
					RecordBrain = Baby.BrainSize();
					if (Eco->Years() > 0.0) Remember(Baby, "was born with the biggest brain yet, " + std::to_string(RecordBrain) + " neurons");
				}
				Born.push_back(Baby);
				++Births;
				if (!AnyNpcChild && Baby.Kind == 0)
				{
					AnyNpcChild = true;
					AddEvent("First child born");
				}
			}

			// Old age, childhood illness and accidents; per year, spread over the days.
			const double Age = P.AgeYears();
			// Infancy and childhood were dangerous: about four in ten children died before 15.
			const SkillEffects& Known = Camps[CampSlot(P.Camp)].Effects;
			const double Young = (Age < 1.0 ? 0.15 : (Age < 5.0 ? 0.06 : (Age < 15.0 ? 0.01 : 0.0))) * Known.ChildDeaths;
			// Medicine, vaccines and antibiotics also spare grown-ups: 0.656 is what the old-world skills give children.
			const double Care = std::pow(std::min(1.0, Known.ChildDeaths / 0.656), 0.8);
			const double Yearly = (0.0004 * std::exp(0.08 * Age) + 0.005) * Care + Young;
			// Predators take the lone more than people in a big camp, and miss those who hide.
			const double Alone = 1.0 / (1.0 + 0.3 * std::min(P.BandSize - 1, 20));
			const double Hidden = P.LastAction == static_cast<int>(Action::Hide) ? 0.3 : 1.0;
			if (Dice.Chance(OverDays(P.Fear * 0.0003 * Alone * Hidden * Known.PredatorDeaths, Days)))
			{
				Die(P, 1);
			}
			else if (Dice.Chance(OverDays(Yearly / 365.0, Days)))
			{
				Die(P, 0);
			}
			else if (P.Health <= 0.0f)
			{
				Die(P, P.Water <= 0.0f ? 3 : (P.Energy <= 0.0f ? 2 : 4));
			}
		}
		Npcs.erase(std::remove_if(Npcs.begin(), Npcs.end(), [](const Npc& P) { return !P.Alive; }), Npcs.end());
		for (Npc& B : Born)
		{
			HighestGeneration = std::max(HighestGeneration, B.Generation);
			Npcs.push_back(std::move(B));
		}
		if (Npcs.empty())
		{
			AddEvent("The last NPC died; the people are gone");
		}
	}

	void StartBand()
	{
		Camp First;
		First.Id = NextCampId++;
		First.Lat = Settings.StartLat;
		First.Lon = Settings.StartLon;
		for (uint16_t& W : First.Words) W = static_cast<uint16_t>(Dice.Next());
		Camps.push_back(First);

		// A band starting later than the run's usual start knows what people really knew by then.
		SkillSet Known = 0;
		for (size_t k = 0; k < AllSkills().size(); ++k)
			if (AllSkills()[k].YearsAgo > Eco->YearsAgo() + 1.0) Known |= SkillSet(1) << k;
		EverKnown |= Known;
		const Genome Base = InstinctGenome();
		for (int i = 0; i < Settings.StartCount; ++i)
		{
			Npc P;
			P.Id = NextId++;
			P.Name = static_cast<uint16_t>(Dice.Next());
			P.Female = i % 2 == 0;
			P.AgeDays = Dice.Range(14.0, 35.0) * 365.0;
			if (HallOfFame.empty())
			{
				P.Genes = std::make_shared<const Genome>(Mutate(Base, 0.3f));
			}
			else
			{
				P.Genes = std::make_shared<const Genome>(Mutate(*HallOfFame[static_cast<size_t>(i) % HallOfFame.size()].second, 0.15f));
			}
			P.FitBrain();
			P.Camp = First.Id;
			P.Skills = Known;
			P.Heading = static_cast<float>(Dice.Range(0.0, 6.283185307179586));
			P.OffsetLat = static_cast<float>(Dice.Range(-0.04, 0.04));
			P.OffsetLon = static_cast<float>(Dice.Range(-0.04, 0.04));
			P.Lat = First.Lat + P.OffsetLat;
			P.Lon = First.Lon + P.OffsetLon;
			Npcs.push_back(P);
		}
		++Arrivals;
		IndexCamps();
	}

	// The other kinds of human alive at this point in the run, a few bands each in their real homes.
	void StartOthers()
	{
		OthersStarted = true;
		for (size_t k = 1; k < OtherKinds().size(); ++k)
			if (StartKind(k)) AddEvent(std::string(OtherKinds()[k].Plural) + " live here too, in their own lands");
	}

	// The real kinds lived on for many thousands of years in places the run is too coarse to hold
	// them through hard times, so until their real last date one that dies out comes back from a
	// refuge; after it, whether they last is up to them.
	// shortcut: stands in for refuges the grid can't see; drop it if the run's density is raised.
	void BringBackOthers()
	{
		uint32_t Alive = 0;
		for (const Npc& P : Npcs) Alive |= 1u << P.Kind;
		// At most once in 1,000 years each: a home too poor to hold them would otherwise refill and
		// empty again every step.
		const double Now = Eco->Years();
		LastReturn.resize(OtherKinds().size(), -1.0e9);
		for (size_t k = 1; k < OtherKinds().size(); ++k)
		{
			if ((Alive >> k & 1u) || Now - LastReturn[k] < 1000.0) continue;
			LastReturn[k] = Now;
			if (StartKind(k)) AddEvent(std::string("A hidden group of ") + OtherKinds()[k].Plural + " comes back from a refuge");
		}
	}

	// A few bands of one other kind in its real homes; false if it was gone by now or nowhere fits.
	bool StartKind(size_t k)
	{
		const HomininKind& K = OtherKinds()[k];
		if (Eco->YearsAgo() < K.LastYearsAgo) return false;
		const Genome Base = InstinctGenome();
		bool Any = false;
		{
			for (const auto& [Lat, Lon] : K.Homes)
			{
				if (!Livable(Lat, Lon)) continue;
				Camp C;
				C.Id = NextCampId++;
				C.Kind = static_cast<uint8_t>(k);
				C.Lat = Lat;
				C.Lon = Lon;
				for (uint16_t& W : C.Words) W = static_cast<uint16_t>(Dice.Next());
				Camps.push_back(C);
				for (int i = 0; i < Settings.StartCount; ++i)
				{
					Npc P;
					P.Id = NextId++;
					P.Name = static_cast<uint16_t>(Dice.Next());
					P.Kind = static_cast<uint8_t>(k);
					P.OtherShare = 1.0f;
					for (int Sk : K.Skills) P.Skills |= SkillSet(1) << Sk;
					P.Own = EffectsOf(P.Skills);
					P.Female = i % 2 == 0;
					P.AgeDays = Dice.Range(14.0, 35.0) * 365.0;
					Genome G = Mutate(Base, 0.3f);
					for (int n = 0; n < K.FewerNeurons && G.Hidden() > 4; ++n) G.RemoveNeuron(G.Hidden() - 1);
					P.Genes = std::make_shared<const Genome>(std::move(G));
					P.FitBrain();
					P.Camp = C.Id;
					P.Heading = static_cast<float>(Dice.Range(0.0, 6.283185307179586));
					P.OffsetLat = static_cast<float>(Dice.Range(-0.04, 0.04));
					P.OffsetLon = static_cast<float>(Dice.Range(-0.04, 0.04));
					P.Lat = Lat + P.OffsetLat;
					P.Lon = Lon + P.OffsetLon;
					Npcs.push_back(P);
				}
				Any = true;
			}
		}
		return Any;
		IndexCamps();
	}

	static std::string KindName(int Kind) { return Kind ? std::string("a ") + OtherKinds()[static_cast<size_t>(Kind)].Name : "an NPC"; }

	// The first time NPCs and each other kind of human come face to face.
	void NoteMeeting(const Camp& A, const Camp& B)
	{
		const int Other = A.Kind ? A.Kind : B.Kind;
		if ((A.Kind && B.Kind) || ((MetKinds >> Other) & 1u)) return;
		MetKinds |= 1u << Other;
		char At[48];
		std::snprintf(At, sizeof(At), " near %.0f, %.0f", A.Lat, A.Lon);
		AddEvent(std::string("NPCs meet ") + OtherKinds()[static_cast<size_t>(Other)].Plural + " for the first time" + At);
	}

	void RememberIfSuccessful(const Npc& P)
	{
		if (P.Kind != 0) return; // New NPC bands take after NPCs only.
		const double Score = P.Children * 100.0 + P.AgeYears();
		if (HallOfFame.size() >= 10 && Score <= HallOfFame.back().first)
		{
			return;
		}
		HallOfFame.emplace_back(Score, P.Genes);
		std::stable_sort(HallOfFame.begin(), HallOfFame.end(), [](const auto& A, const auto& B) { return A.first > B.first; });
		if (HallOfFame.size() > 10)
		{
			HallOfFame.pop_back();
		}
	}

	void Die(Npc& P, int Cause)
	{
		RememberIfSuccessful(P);
		static const char* FirstDeath[5] = {nullptr, "First NPC killed by a predator", "First NPC starved",
			"First NPC died of thirst", "First NPC died of an injury"};
		P.Alive = false;
		++Deaths;
		++DeathsThisYear;
		++CauseThisYear[static_cast<size_t>(std::clamp(Cause, 0, 4))];
		if (Cause == 3 && !Camps.empty()) ThirstWaterThisYear += Camps[CampSlot(P.Camp)].BestWater;
		if (Cause == 2 && !Camps.empty())
		{
			const Camp& C = Camps[CampSlot(P.Camp)];
			const double Heads = std::max<size_t>(1, C.Members.size());
			HungerThisYear[0] += std::abs(C.Lat), HungerThisYear[1] += C.ForageKg / Heads, HungerThisYear[2] += C.Store / Heads;
			HungerThisYear[3] += C.State ? 1.0 : 0.0, HungerThisYear[4] += P.AgeYears() < 5.0 ? 1.0 : 0.0, HungerThisYear[5] += Heads;
		}
		const size_t Band = std::min<size_t>(19, static_cast<size_t>(std::max(0.0, P.AgeYears()) / 5.0));
		WorldDead[Band] += 1.0;
		if (!Camps.empty())
			if (const uint32_t St = Camps[CampSlot(P.Camp)].State) StateDead[St][Band] += 1.0;
		if (!Camps.empty() && P.Status >= 2) // Inheritance: the eldest child in the band takes up what they leave.
		{
			Npc* Heir = nullptr;
			for (int i : Camps[CampSlot(P.Camp)].Members)
				if (Npc& Q = Npcs[static_cast<size_t>(i)]; Q.Alive && (Q.Mother == P.Id || Q.Father == P.Id) && (!Heir || Q.AgeDays > Heir->AgeDays)) Heir = &Q;
			if (Heir && Heir->Status < P.Status) Heir->Status = P.Status, ++Inheritances;
		}
		if (!Camps.empty())
		{
			Camp& C = Camps[CampSlot(P.Camp)];
			C.DeathsLately += 1;
			// Those who loved them grieve.
			for (int i : C.Members)
			{
				Npc& Q = Npcs[static_cast<size_t>(i)];
				const float Love = Q.TrustIn(P.Id);
				if (&Q == &P || Love < 0.3f) continue;
				Q.Grief = std::max(Q.Grief, Love);
				if (!AnyGrief)
				{
					AnyGrief = true;
					AddEvent(PersonName(Q.Name) + " grieves for " + PersonName(P.Name) + ": the first sorrow anyone feels for someone they loved");
				}
			}
		}
		auto Story = Notables.find(P.Id);
		if (Story != Notables.end())
		{
			static const char* How[5] = {"of old age or illness", "killed by a predator", "of hunger", "of thirst", "of an injury"};
			char Line[160];
			std::snprintf(Line, sizeof(Line), "Died in year %.0f, aged %.0f, %s, near %.0f, %.0f, knowing %d skills", Eco->Years(), P.AgeYears(), How[Cause],
				P.Lat, P.Lon, P.Skills.Count());
			Story->second.Dead = true;
			Story->second.Death = Line;
		}
		Causes[Cause] += 1;
		if (FirstDeath[Cause] && !AnyDeathBy[Cause] && P.Kind == 0)
		{
			AnyDeathBy[Cause] = true;
			AddEvent(FirstDeath[Cause]);
		}
	}

	// 0 Africa, 1 Asia, 2 Europe, 3 Australia, 4 the Americas, 5 elsewhere.
	// A band names a land in its own speech: a new word built from its words for sun and plant.
	static std::string LandName(const Camp& C, int Region)
	{
		std::string Called = SayWord(static_cast<uint16_t>(C.Words[12] * 31u + C.Words[11] + static_cast<uint32_t>(Region) * 7919u));
		Called[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(Called[0])));
		return Called;
	}

	void NoteRegion(double Lat, double Lon, const Npc* Who = nullptr)
	{
		static const char* RegionNames[6] = {"Africa", "Asia", "Europe", "Australia", "the Americas", "a new land"};
		const int Region = RegionOf(Lat, Lon);
		if (!Regions[Region])
		{
			Regions[Region] = true;
			std::string Called;
			if (Who && !Camps.empty())
			{
				Called = LandName(Camps[CampSlot(Who->Camp)], Region);
				PlaceNames[Region] = Called;
			}
			char At[48];
			std::snprintf(At, sizeof(At), " (near %.0f, %.0f)", Lat, Lon);
			const std::string Where = std::string(RegionNames[Region]) + (Called.empty() ? "" : ", which they call " + Called) + At;
			AddEvent("First NPC sets foot in " + Where);
			if (Who) Remember(*Who, "was the first to set foot in " + Where);
		}
	}

	// ---- Sickness (see Diseases.h) ----------------------------------------------------------

	static float ResistanceTo(const Camp& C, uint16_t Id, double Year, bool* Immune = nullptr)
	{
		for (const auto& [D, When] : C.Exposed)
			if (D == Id)
			{
				if (Immune) *Immune = Year - When < 25.0; // Those who lived through it are still alive.
				return 0.35f;
			}
		if (Immune) *Immune = false;
		return 1.0f;
	}

	void Catch(Camp& C, uint16_t Id)
	{
		bool Immune = false;
		if (C.Sick || C.Members.empty()) return;
		ResistanceTo(C, Id, Eco->Years(), &Immune);
		if (Immune) return;
		static const int Vaccines = SkillNamed("vaccines");
		if (Has(C.Known, Vaccines) && Dice.Chance(0.8)) return;
		C.Sick = Id, C.SickDays = 0;
		Diseases[Id - 1u].Bands += 1;
	}

	// Sick bands lose people and pass the sickness on; once a year new sicknesses may arise.
	void Sicken(int Days)
	{
		static const int Medicine = SkillNamed("medicine"), Vaccines = SkillNamed("vaccines"), Antibiotics = SkillNamed("antibiotics"),
			Roads = SkillNamed("roads"), Cities = SkillNamed("cities"), Flight = SkillNamed("flight"), Rail = SkillNamed("railways");
		const double Year = Eco->Years();
		bool AnyDied = false;
		std::vector<std::pair<size_t, uint16_t>> Passed;
		for (size_t c = 0; c < Camps.size(); ++c)
		{
			Camp& C = Camps[c];
			if (!C.Sick) continue;
			Disease& D = Diseases[C.Sick - 1u];
			const Polity* Home = C.State ? StateById(C.State) : nullptr;
			const double Cure = (Has(C.Known, Medicine) ? 0.75 : 1.0) * (Has(C.Known, Antibiotics) ? 0.4 : 1.0) * (Has(C.Known, Vaccines) ? 0.5 : 1.0) *
				(Home && Hospitals(*Home) ? 0.7 : 1.0);
			const double Toll = D.Deadliness * ResistanceTo(C, D.Id, Year) * Cure * std::min(1.0, static_cast<double>(Days) / D.Days);
			for (int i : C.Members)
			{
				Npc& P = Npcs[static_cast<size_t>(i)];
				const double Age = P.AgeYears();
				const double Frail = Age < 5.0 || Age > 60.0 ? 1.6 : (P.Energy < 0.3f ? 1.5 : 1.0); // The young, old and hungry die more.
				if (P.Alive && Dice.Chance(std::min(0.95, Toll * Frail)))
				{
					Die(P, 0);
					AnyDied = true;
					D.Killed += 1, D.KilledThisYear += 1, ++DiseaseDeaths;
				}
				else if (P.Alive && Dice.Chance(OverDays(0.0003 * (2.0 - BarrierIntegrity(Age)), Days))) P.Conditions |= Encephalitis, Lesion(P, Dice); // It reached the brain.
			}
			// It passes to bands nearby, along the state's roads to its capital, and with armies to the enemy.
			const double Pass = OverDays(0.02 * D.Spread * (Home && Sanitation(*Home) ? 0.4 : 1.0), Days); // Clean water and sewers stop much of it.
			for (int N : CampSlotsNear(C.Lat, C.Lon, Has(C.Known, Roads) ? 150.0 : 80.0))
				if (static_cast<size_t>(N) != c && Dice.Chance(Pass)) Passed.push_back({static_cast<size_t>(N), C.Sick});
			if (const Polity* S = C.State ? StateById(C.State) : nullptr)
			{
				auto It = CampSlots.find(S->Capital);
				if (It != CampSlots.end() && Dice.Chance(OverDays(0.01 * D.Spread, Days))) Passed.push_back({static_cast<size_t>(It->second), C.Sick});
				// Along trade routes, faster by rail and far faster by air; a state that can watch for it by
				// telegraph and knows medicine quarantines travellers.
				const double Travel = Has(S->Known, Flight) ? 5.0 : Has(S->Known, Rail) ? 2.0 : 1.0;
				for (uint32_t T : S->Partners)
					if (const Polity* P = StateById(T))
					{
						const double Shut = Quarantines(*P) ? 0.3 : 1.0;
						auto Ip = CampSlots.find(P->Capital);
						if (Ip != CampSlots.end() && C.Id == S->Capital && Dice.Chance(OverDays(0.01 * D.Spread * Travel * Shut, Days))) Passed.push_back({static_cast<size_t>(Ip->second), C.Sick});
					}
				if (const Polity* E = StateById(S->Enemy))
				{
					auto Ie = CampSlots.find(E->Capital);
					if (Ie != CampSlots.end() && Dice.Chance(OverDays(0.005 * D.Spread, Days))) Passed.push_back({static_cast<size_t>(Ie->second), C.Sick});
				}
			}
			C.SickDays += Days;
			if (C.SickDays >= D.Days)
			{
				bool Found = false;
				for (auto& E : C.Exposed)
					if (E.first == C.Sick) E.second = static_cast<float>(Year), Found = true;
				if (!Found) C.Exposed.push_back({C.Sick, static_cast<float>(Year)});
				C.Sick = 0, C.SickDays = 0;
			}
		}
		for (const auto& [Slot, Id] : Passed) Catch(Camps[Slot], Id);
		if (AnyDied)
		{
			Npcs.erase(std::remove_if(Npcs.begin(), Npcs.end(), [](const Npc& P) { return !P.Alive; }), Npcs.end());
			IndexCamps();
		}

		DiseaseDays += Days;
		if (DiseaseDays < 365) return;
		DiseaseDays -= 365;
		// Great plagues: a sickness that killed one in fifty this year.
		const double Alive = std::max<double>(1.0, static_cast<double>(Npcs.size()));
		for (Disease& D : Diseases)
		{
			if (D.KilledThisYear >= 200 && static_cast<double>(D.KilledThisYear) > Alive * 0.02)
			{
				D.Waves += 1;
				char Pct[32];
				std::snprintf(Pct, sizeof(Pct), "%.1f%%", 100.0 * static_cast<double>(D.KilledThisYear) / (Alive + static_cast<double>(D.KilledThisYear)));
				AddEvent("A great plague: the sickness " + DiseaseName(D) + " kills " + std::to_string(D.KilledThisYear) + " people this year, " + Pct + " of the world");
			}
			D.KilledThisYear = 0;
		}
		// New sicknesses jump from kept animals, or arise in crowded cities.
		std::unordered_map<uint32_t, int> Kept;
		for (const AnimalGroup& G : Eco->Groups())
			if (G.Herder && G.Count >= 1.0) Kept[G.Herder] = G.SpeciesIndex;
		for (const auto& [Herder, Kind] : Kept)
		{
			auto It = CampSlots.find(static_cast<int>(Herder));
			if (It == CampSlots.end()) continue;
			const Camp& C = Camps[static_cast<size_t>(It->second)];
			const double Crowd = C.State ? 3.0 : 1.0;
			if (C.Sick || C.Members.size() < 10 || !Dice.Chance(1e-5 * Crowd) || Diseases.size() >= 60000) continue;
			NewDisease(static_cast<size_t>(It->second), Kind);
		}
		for (const Polity& S : States)
		{
			auto It = CampSlots.find(S.Capital);
			if (S.City && It != CampSlots.end() && !Camps[static_cast<size_t>(It->second)].Sick && Has(S.Known, Cities) && Dice.Chance(1e-4 * std::clamp(S.CapitalPeople / 500.0, 1.0, 10.0)) && Diseases.size() < 60000)
				NewDisease(static_cast<size_t>(It->second), -1);
		}
	}

	static bool Quarantines(const Polity& S)
	{
		static const int Medicine = SkillNamed("medicine"), Telegraph = SkillNamed("telegraph");
		return Has(S.Known, Medicine) && Has(S.Known, Telegraph);
	}
	void NewDisease(size_t Slot, int Source)
	{
		const Camp& C = Camps[Slot];
		const uint16_t Id = StartDisease(Slot, Source, static_cast<float>(Dice.Range(0.03, 0.45)), static_cast<float>(Dice.Range(0.4, 2.0)),
			static_cast<int>(Dice.Range(30.0, 120.0)));
		const Disease& D = Diseases[Id - 1u];
		static const char* Lands[6] = {"Africa", "Asia", "Europe", "Australia", "the Americas", "elsewhere"};
		char Pct[24];
		std::snprintf(Pct, sizeof(Pct), "%.0f%%", D.Deadliness * 100.0);
		const std::string Where = std::string(" in ") + Lands[RegionOf(C.Lat, C.Lon)];
		if (Diseases.size() == 1)
			AddEvent("The first sickness to pass from band to band, " + DiseaseName(D) + ", appears" + Where + ". It kills up to " + Pct + " of those who catch it");
		else if (D.Deadliness >= 0.25f)
			AddEvent("A deadly new sickness, " + DiseaseName(D) + ", appears" + Where + ". It kills up to " + Pct + " of those who catch it");
	}

	// ---- States above the band (see Polities.h) -----------------------------------------------

	static int SkillNamed(const char* Name)
	{
		const auto& L = AllSkills();
		for (size_t k = 0; k < L.size(); ++k)
			if (L[k].Name == Name) return static_cast<int>(k);
		return -1;
	}
	static bool Has(SkillSet Known, int Skill) { return Skill >= 0 && Knows(Known, Skill); }

	// Camps within Km of a point, as slots into Camps.
	std::vector<int> CampSlotsNear(double Lat, double Lon, double Km) const
	{
		std::vector<int> Out;
		const int Rows = static_cast<int>(std::ceil(Km / kKmPerDegree));
		const int Cols = std::min(180, static_cast<int>(std::ceil(Km / (kKmPerDegree * std::max(0.05, std::cos(Lat * kPi / 180.0))))));
		const int R0 = GridRow(Lat), C0 = GridCol(Lon);
		for (int r = R0 - Rows; r <= R0 + Rows; ++r)
			for (int c = C0 - Cols; c <= C0 + Cols; ++c)
			{
				auto It = CampGrid.find(GridKey(r, c));
				if (It == CampGrid.end()) continue;
				for (int Slot : It->second)
					if (DistanceKm(Lat, Lon, Camps[Slot].Lat, Camps[Slot].Lon) < Km) Out.push_back(Slot);
			}
		std::sort(Out.begin(), Out.end()); // The grid is a hash map: keep the order fixed so the dice fall the same way.
		return Out;
	}
	static bool Shares(const Camp& C, uint32_t Faith) { return Faith && std::find(C.Faith.begin(), C.Faith.end(), Faith) != C.Faith.end(); }

	// Once a year: kingdoms with ocean-going ships send a band of settlers to a far shore. Where
	// they land among strangers, the sicknesses of home come with them, and the people there have
	// never met them.
	void Voyages()
	{
		static const int Ships = SkillNamed("sailing ships"), Compass = SkillNamed("compass"), Steam = SkillNamed("steam engines");
		for (size_t s = 0; s < States.size(); ++s)
		{
			Polity& S = States[s];
			if (S.Tier < Kingdom || !Has(S.Known, Ships) || !Dice.Chance(Has(S.Known, Compass) ? 0.04 : 0.02)) continue;
			Voyage(S, Has(S.Known, Steam) ? 20000.0 : Has(S.Known, Compass) ? 8000.0 : 3000.0);
		}
	}

	// One voyage from a state: true if settlers landed somewhere.
	bool Voyage(Polity& S, double Range)
	{
		// A shore band of the state, not its capital, sets sail.
		std::vector<int> Shore;
		for (size_t c = 0; c < Camps.size(); ++c)
			if (Camps[c].State == S.Id && Camps[c].Id != S.Capital && !Camps[c].Members.empty() && ShoreFood(Camps[c].Lat, Camps[c].Lon) > 0.0) Shore.push_back(static_cast<int>(c));
		const int From = Shore.empty() ? -1 : Shore[std::min(Shore.size() - 1, static_cast<size_t>(Dice.Uniform() * static_cast<double>(Shore.size())))];
		if (From < 0) return false;
		Camp& C = Camps[static_cast<size_t>(From)];
		const int Home = RegionOf(C.Lat, C.Lon);
		// A far shore where the band can live.
		double La = 0.0, Lo = 0.0;
		bool Found = false;
		for (int Tries = 0; Tries < 60 && !Found; ++Tries)
		{
			Offset(C.Lat, C.Lon, Dice.Uniform() * 2.0 * kPi, Range * (0.3 + 0.7 * Dice.Uniform()), La, Lo);
			Found = std::abs(La) < 70.0 && Eco->IsLand(La, Lo) && ShoreFood(La, Lo) > 0.0 && LivableFor(C.Kind, La, Lo, true) && DistanceKm(C.Lat, C.Lon, La, Lo) > 800.0;
		}
		if (!Found) return false;
		GridRemove(From);
		C.Lat = La, C.Lon = Lo, C.DaysHere = 0;
		GridAdd(From);
		++Colonies;
		const int There = RegionOf(La, Lo);
		const std::string Name = StateName(S), Land = PlaceNames[static_cast<size_t>(There)].empty() ? std::string("a new land") : PlaceNames[static_cast<size_t>(There)];
		if (!AnyVoyage) AnyVoyage = true, AddEvent("The first voyage across the open sea: settlers from " + Name + " sail to " + Land);
		// First contact: strangers already living near the landing.
		bool Strangers = false;
		for (int N : CampSlotsNear(La, Lo, 300.0))
			if (N != From && !Camps[static_cast<size_t>(N)].Members.empty() && Camps[static_cast<size_t>(N)].State != S.Id && !Understand(Camps[static_cast<size_t>(N)], C)) Strangers = true;
		if (!Strangers) return true;
		// The deadliest sickness that ever arose in the settlers' homeland comes ashore with them.
		const Disease* Worst = nullptr;
		for (const Disease& D : Diseases)
			if (RegionOf(D.Lat, D.Lon) == Home && (!Worst || D.Deadliness > Worst->Deadliness)) Worst = &D;
		std::string Text = "Settlers from " + Name + " land in " + Land + ", among people who have never met them";
		if (Worst && There != Home && !C.Sick)
		{
			C.Sick = Worst->Id, C.SickDays = 0;
			Text += "; they bring the sickness " + DiseaseName(*Worst) + " with them";
		}
		if (There != Home || S.Tier >= Empire) AddEvent(Text);
		return true;
	}

	// Once a year: earthquakes where the plates meet (with tsunamis on the coast), hurricanes in
	// the warm-sea belts, river floods and droughts strike the bands there. Cities suffer most from
	// quakes; warning systems and weather forecasts cut the toll in the computer age.
	void Disasters()
	{
		struct Zone { double La0, La1, Lo0, Lo1; };
		static const Zone Faults[] = {{30, 45, 130, 146}, {-10, 5, 95, 130}, {5, 20, 118, 127}, {-45, 5, -80, -68}, {10, 20, -105, -83}, {32, 42, -125, -115},
			{52, 62, -165, -140}, {34, 40, 26, 60}, {26, 36, 70, 95}, {36, 46, 10, 28}, {26, 40, 98, 106}, {-46, -35, 166, 179}};
		static const Zone Storms[] = {{10, 30, -98, -60}, {8, 30, 110, 150}, {12, 23, 80, 95}, {-25, -10, 110, 155}, {-25, -12, 35, 55}};
		static const int Computers = SkillNamed("computers"), Farming = SkillNamed("farming");
		auto Strike = [&](double La, double Lo, double Km, double Share, double Spoil, bool ShoreOnly, int Kind, const char* What)
		{
			int Dead = 0;
			const Polity* HitCity = nullptr;
			for (int N : CampSlotsNear(La, Lo, Km))
			{
				Camp& C = Camps[static_cast<size_t>(N)];
				if (C.Members.empty() || (ShoreOnly && ShoreFood(C.Lat, C.Lon) <= 0.0)) continue;
				Polity* S = C.State ? StateById(C.State) : nullptr;
				const bool InCity = S && S->City && S->Capital == C.Id;
				if (InCity) HitCity = S, S->Treasury *= Kind == 0 ? 0.7f : 0.9f;
				const double Rate = Share * (InCity && Kind == 0 ? 2.0 : 1.0) * (Has(C.Known, Computers) ? 0.3 : 1.0);
				for (int i : C.Members)
				{
					Npc& P = Npcs[static_cast<size_t>(i)];
					if (P.Health > 0.0f && Dice.Chance(Rate)) P.Health = 0.0f, ++Dead;
				}
				C.Store *= static_cast<float>(1.0 - Spoil);
			}
			DisasterDead += Dead;
			Struck[static_cast<size_t>(Kind)] += 1;
			char Buf[96];
			std::snprintf(Buf, sizeof(Buf), " near %.1f, %.1f kills %d", La, Lo, Dead);
			if (HitCity && HitCity->Tier >= Kingdom) AddEvent(std::string(What) + Buf + " and strikes the city of " + PersonName(HitCity->City) + " in " + StateName(*HitCity));
			else if (Dead >= 50 || (Dead > 0 && !(DisastersSeen & (1 << Kind)))) AddEvent(std::string(What) + Buf);
			if (Dead > 0) DisastersSeen |= 1 << Kind;
		};
		for (const Zone& Z : Faults)
		{
			if (!Dice.Chance(0.3)) continue;
			const double La = Z.La0 + Dice.Uniform() * (Z.La1 - Z.La0), Lo = Z.Lo0 + Dice.Uniform() * (Z.Lo1 - Z.Lo0);
			Strike(La, Lo, 100.0, 0.05, 0.3, false, 0, "An earthquake");
			if (ShoreFood(La, Lo) > 0.0 && Dice.Chance(0.3)) Strike(La, Lo, 500.0, 0.1, 0.5, true, 1, "A tsunami");
		}
		for (const Zone& Z : Storms)
			if (Dice.Chance(0.5)) Strike(Z.La0 + Dice.Uniform() * (Z.La1 - Z.La0), Z.Lo0 + Dice.Uniform() * (Z.Lo1 - Z.Lo0), 200.0, 0.02, 0.5, true, 2, "A hurricane");
		// River floods: farmers live on the rich flood plains.
		for (size_t c = 0; c < Camps.size(); ++c)
		{
			const Camp& C = Camps[c];
			if (C.Members.empty() || !Has(C.Known, Farming) || !Dice.Chance(0.002) || Eco->RiverAt(C.Lat, C.Lon) < 0.5) continue;
			Strike(C.Lat, C.Lon, 30.0, 0.03, 0.6, false, 3, "A great river flood");
		}
		// Droughts: a season or more without rain somewhere on land.
		for (int k = 0; k < 3; ++k)
		{
			const double La = -40.0 + Dice.Uniform() * 100.0, Lo = -180.0 + Dice.Uniform() * 360.0;
			if (!Eco->IsLand(La, Lo) || !Dice.Chance(0.3)) continue;
			Strike(La, Lo, 500.0, 0.0, 0.7, false, 4, "A drought");
		}
	}

	// A state that has learned to write takes up the script of a state it trades with, or makes its own.
	void TakeScript(Polity& S)
	{
		static const int Writing = SkillNamed("writing");
		if (S.Script || !Has(S.Known, Writing)) return;
		for (uint32_t P : S.Partners)
			if (const Polity* T = StateById(P); T && T->Script && Dice.Chance(0.7))
			{
				S.Script = T->Script;
				return;
			}
		S.Script = static_cast<uint16_t>(S.Word * 389u + S.Id * 11u + 1u);
		std::string T = StateName(S) + " makes a script of its own, the " + PersonName(S.Script) + " letters";
		T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
		if (!AnyScript || S.Tier >= Kingdom) AddEvent(AnyScript ? T : "The first script: " + StateName(S) + " makes its own, the " + PersonName(S.Script) + " letters");
		AnyScript = true;
	}

	// Hospitals in a state's towns, once medicine and writing are known.
	static int Hospitals(const Polity& S)
	{
		static const int Medicine = SkillNamed("medicine"), Writing = SkillNamed("writing");
		return Has(S.Known, Medicine) && Has(S.Known, Writing) ? std::max(1, S.Towns) : 0;
	}
	// Villages dig wells down to the ground water.
	// shortcut: wells are counted but don't add water: letting them did shrink cities by a fifth to a half in test
	// worlds (bands stopped gathering by rivers); upgrade with a ground-water map and well depth.
	static bool Wells(const Camp& C)
	{
		static const int Villages = SkillNamed("villages");
		return Has(C.Known, Villages);
	}
	// A capital city brings water in from far away along aqueducts (or qanats), once its builders can measure and level.
	static bool Aqueducts(const Polity& S)
	{
		static const int Cities = SkillNamed("cities"), Maths = SkillNamed("mathematics");
		return S.City && Has(S.Known, Cities) && Has(S.Known, Maths);
	}
	// The first well, aqueduct and city with clean water and sewers, each noted once.
	void NoteWater(const Polity* S)
	{
		auto First = [&](int Bit, bool Now, const std::string& Text) { if (Now && !(WaterSeen & Bit)) WaterSeen |= static_cast<uint8_t>(Bit), AddEvent(Text); };
		if (!S)
		{
			for (const Camp& C : Camps)
				if (!C.Members.empty() && Wells(C)) { First(1, true, "The first well: a village digs down to the water under its feet"); break; }
			for (const Camp& C : Camps)
				if (!AnyMusic && !C.Members.empty() && Music(C))
				{
					AnyMusic = true;
					AddEvent("The first music: a band that calls its land " + LandName(C, RegionOf(C.Lat, C.Lon)) + " carves a flute from a bird's bone and sings and dances around the fire");
					break;
				}
			return;
		}
		First(2, Aqueducts(*S), "The first aqueduct brings water from far away into the city of " + PersonName(S->City) + " in " + StateName(*S));
		First(4, Sanitation(*S), "The first clean water and sewers, in the city of " + PersonName(S->City) + " in " + StateName(*S) + ": fewer people catch sicknesses from dirty water");
	}

	// Clean water and sewers: cities with medicine and steam pumps.
	static bool Sanitation(const Polity& S)
	{
		static const int Medicine = SkillNamed("medicine"), Steam = SkillNamed("steam engines");
		return S.City && Has(S.Known, Medicine) && Has(S.Known, Steam);
	}

	// Whether a state has nuclear weapons: atomic power and rockets to carry them.
	static bool Nuclear(const Polity& S)
	{
		static const int Atom = SkillNamed("nuclear power"), Rockets = SkillNamed("rockets"), Factories = SkillNamed("factories");
		return Has(S.Known, Atom) && Has(S.Known, Rockets) && Has(S.Known, Factories) && S.Universities > 0 && S.Literacy >= 0.4f;
	}
	// Two nuclear states seldom dare to fight.
	bool Deterred(const Polity& A, const Polity& B) { return Nuclear(A) && Nuclear(B) && !Dice.Chance(0.1); }
	// Members of the league of nations: states with the telegraph once the league exists.
	bool InLeague(const Polity& S) const
	{
		static const int Telegraph = SkillNamed("telegraph");
		return LeagueYear > 0.0 && S.Tier >= Kingdom && Has(S.Known, Telegraph);
	}

	// Once a year, the world as a whole: wars between alliances big enough to be world wars;
	// nuclear weapons, their use in war and their accidents; a league of nations once the
	// telegraph ties states together; the internet sharing all knowledge; and thinking machines.
	void GlobalAge()
	{
		static const int Telegraph = SkillNamed("telegraph"), Internet = SkillNamed("the internet"), AI = SkillNamed("artificial intelligence"), Engines = SkillNamed("engines");
		const double World = std::max(1, Alive());
		// World war: industrial states holding a third of the world's people fight industrial
		// enemies at once, on three or more continents.
		// Only the great powers (the eight biggest states) make a world war: with a hundred nations,
		// some small ones are always fighting somewhere, which is not a world war.
		std::vector<const Polity*> Powers;
		for (const Polity& S : States) if (S.Bands > 0) Powers.push_back(&S);
		std::partial_sort(Powers.begin(), Powers.begin() + std::min<size_t>(8, Powers.size()), Powers.end(), [](const Polity* A, const Polity* B) { return A->Members > B->Members; });
		Powers.resize(std::min<size_t>(8, Powers.size()));
		int Fighting = 0, Sides = 0, Lands = 0;
		for (const Polity* S : Powers)
			if (const Polity* E = S->Enemy ? StateById(S->Enemy) : nullptr; E && Has(S->Known, Engines) && Has(E->Known, Engines))
				Fighting += S->Members, ++Sides, Lands |= 1 << RegionOf(S->Lat, S->Lon);
		// Once begun, it lasts while three great powers still fight.
		const bool Big = InWorldWar ? Sides >= 3 : Sides >= 4 && Fighting >= World / 3.0 && std::bitset<32>(static_cast<unsigned>(Lands)).count() >= 3;
		if (Big && !InWorldWar && Eco->Years() - WorldWarEnded > 20.0) // Fighting that flares again within 20 years is the same war.
		{
			InWorldWar = true, ++WorldWars, WorldWarBegan = Eco->Years();
			AddEvent("World war " + std::to_string(WorldWars) + ": " + std::to_string(Sides) + " industrial states, with " + std::to_string(Fighting) + " people, are at war at once");
		}
		if (InWorldWar && WorldWarBegan < -1e8) WorldWarBegan = Eco->Years();
		// Exhaustion: a world war ends within eight years; the great powers settle even if small wars go on.
		else if ((!Big || Eco->Years() - WorldWarBegan >= 8.0) && InWorldWar) InWorldWar = false, WorldWarEnded = Eco->Years(), AddEvent("World war " + std::to_string(WorldWars) + " ends");
		// Nuclear weapons: the first, their use in a war, and accidents.
		for (Polity& S : States)
		{
			if (!Nuclear(S)) continue;
			if (!AnyBomb)
			{
				std::string T = StateName(S) + " builds the first nuclear weapon";
				T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
				AnyBomb = true, AddEvent(T);
			}
			Polity* E = StateById(S.Enemy);
			// Deterrence holds between nuclear states; against others the bomb is used only in a total war, and seldom again once its horror is seen.
			if (E && Dice.Chance(Nuclear(*E) ? 0.002 : !InWorldWar ? 0.0001 : NuclearWars == 0 ? 0.01 : 0.001))
			{
				AddEvent("Nuclear war: " + StateName(S) + " destroys the capital of " + StateName(*E) + (Nuclear(*E) ? ", and is destroyed in turn" : ""));
				Eco->Strike("A nuclear strike", E->Lat, E->Lon, 0.1, 3.0, 60.0, 0.0);
				if (Nuclear(*E)) Eco->Strike("A nuclear strike", S.Lat, S.Lon, 0.3, 5.0, 60.0, 0.0);
				++NuclearWars;
			}
			else if (Dice.Chance(0.0005)) AddEvent("A nuclear accident in " + StateName(S) + " poisons the land around it"), Eco->Strike("A nuclear accident", S.Lat, S.Lon, 0.0, 0.0, 15.0, 0.0);
		}
		// The league of nations.
		if (LeagueYear <= 0.0)
		{
			int Wired = 0;
			for (const Polity& S : States) Wired += S.Tier >= Kingdom && Has(S.Known, Telegraph);
			if (Wired >= 5) LeagueYear = Eco->Years(), AddEvent("The league of nations: " + std::to_string(Wired) + " states agree to settle quarrels by talking");
		}
		if (LeagueYear > 0.0 && WorldCourt == 0.0 && ConstitutionStates() >= 5)
			WorldCourt = Eco->Years(), AddEvent("A world court sits: states with constitutions agree to judge war crimes and quarrels between them by law");
		// The internet: once half the world is online, everyone online can learn what anyone online knows.
		SkillSet Online = 0;
		double OnlinePeople = 0.0;
		for (const Polity& S : States)
			if (Has(S.Known, Internet)) Online |= S.Known, OnlinePeople += S.Members;
		if (OnlinePeople >= World / 2.0)
		{
			if (!AnyWeb) AnyWeb = true, AddEvent("Half the world is online: anyone connected can learn what anyone connected knows");
			for (Polity& S : States)
				if (Has(S.Known, Internet)) S.Heard |= Online;
		}
		for (const Polity& S : States)
			if (Has(S.Known, AI) && !AnyAI) AnyAI = true, AddEvent("In " + StateName(S) + ", thinking machines begin to work beside people");
	}

public:
	// Years a newborn would live if this year's death rate at each age held all its life.
	static double PeriodLife(const std::array<double, 20>& Dead, const std::array<double, 20>& Alive)
	{
		double Years = 0.0, Surviving = 1.0, Rate = 0.0;
		for (size_t b = 0; b < 20; ++b)
		{
			if (Alive[b] > 0.0) Rate = Dead[b] / Alive[b]; // An empty age group keeps the rate of the one before.
			if (b == 19) return Years + Surviving / std::max(Rate, 0.2);
			const double Dies = 1.0 - std::exp(-5.0 * Rate);
			Years += 5.0 * Surviving * (1.0 - Dies / 2.0), Surviving *= 1.0 - Dies;
		}
		return Years;
	}
private:
	// Once a year: how long people live, and how many are born and die for every thousand alive.
	// Once a year: people rise and fall. Learning, trade and valour raise commoners; hunger and
	// defeat bring the well-off down; conquerors with slavery enslave, abolition frees; rulers are great.
	void Stations()
	{
		RisesLastYear = 0;
		// Widows and widowers; and, where women have the vote, some marriages end in divorce.
		std::unordered_map<uint32_t, size_t> Where;
		for (size_t i = 0; i < Npcs.size(); ++i) Where[Npcs[i].Id] = i;
		long long Grown = 0, Wed = 0;
		for (Npc& P : Npcs)
		{
			if (P.AgeYears() >= 18.0) ++Grown;
			if (!P.Spouse) continue;
			auto It = Where.find(P.Spouse);
			if (It == Where.end()) { P.Spouse = 0; continue; }
			Npc& Q = Npcs[It->second];
			if (Q.Spouse != P.Id) { P.Spouse = 0; continue; }
			const Camp& C = Camps[CampSlot(P.Camp)];
			const Polity* S = C.State ? StateById(C.State) : nullptr;
			if (P.Female && S && S->Rights >= 3 && S->Secular > 0.3f && Dice.Chance(0.01)) { P.Spouse = Q.Spouse = 0, ++Divorces; continue; }
			if (P.AgeYears() >= 18.0) ++Wed;
		}
		MarriedShare = Grown ? static_cast<double>(Wed) / static_cast<double>(Grown) : 0.0;
		for (Npc& P : Npcs)
		{
			const Camp& C = Camps[CampSlot(P.Camp)];
			const Polity* S = C.State ? StateById(C.State) : nullptr;
			if (!S) { P.Status = 1; continue; }
			if (P.Id == S->Ruler) { P.Status = 3; continue; }
			if (P.Status == 0) { if (!S->Slavery) P.Status = 1; continue; }
			if (P.Status == 1 && S->Slavery && S->Conquests > 0 && Dice.Chance(0.002)) { P.Status = 0; continue; }
			if (P.AgeYears() < 15.0) continue;
			const int J = JobOf(P);
			const bool Learned = Reads(P) && (J == JobMerchant || J == JobScribe || J == JobTeacher || J == JobDoctor || J == JobEngineer || J == JobScientist || J == JobProgrammer);
			const bool Hungry = S->Price > 3.0f;
			if (P.Status == 1 && (Learned ? Dice.Chance(0.05) : (J == JobSoldier && S->Enemy && Dice.Chance(0.01)))) ++P.Status, ++RisesLastYear;
			else if (P.Status == 2 && (J == JobMerchant || J == JobScientist) && S->Inequality > 2.0f && Dice.Chance(0.005)) ++P.Status, ++RisesLastYear;
			else if (P.Status >= 2 && Hungry && Dice.Chance(0.02)) --P.Status;
			else if (P.Status == 3 && S->Revolutions > 0 && S->Gov != Monarchy && S->Gov != Aristocracy && Dice.Chance(0.01)) --P.Status; // Old wealth thins out after a revolution.
		}
	}

	void Census()
	{
		Stations();
		const double Alive = std::max(1.0, static_cast<double>(Npcs.size()));
		// Life expectancy at birth from this year's death rate at each age (a period life table), not the mean
		// age at death, which a growing people with many children pulls far too low.
		AgeBands WorldAlive{};
		std::unordered_map<uint32_t, AgeBands> StateAlive;
		for (const Npc& P : Npcs)
		{
			const size_t Band = std::min<size_t>(19, static_cast<size_t>(std::max(0.0, P.AgeYears()) / 5.0));
			WorldAlive[Band] += 1.0;
			if (!Camps.empty())
				if (const uint32_t St = Camps[CampSlot(P.Camp)].State) StateAlive[St][Band] += 1.0;
		}
		if (DeathsThisYear > 0) LifeExpectancy = PeriodLife(WorldDead, WorldAlive);
		BirthRate = BirthsAtCensus < 0 ? 0.0 : 1000.0 * static_cast<double>(Births - BirthsAtCensus) / Alive; // The first year after a start or a load is partial.
		DeathRate = 1000.0 * static_cast<double>(DeathsThisYear) / Alive;
		const bool Enough = DeathsThisYear >= 50 && BirthsAtCensus >= 0;
		DeathsThisYear = 0, BirthsAtCensus = Births, DeadLastYear = WorldDead, WorldDead = AgeBands{}, ThirstWaterLastYear = ThirstWaterThisYear, ThirstWaterThisYear = 0.0, HungerLastYear = HungerThisYear, HungerThisYear = {}, CauseLastYear = CauseThisYear, CauseThisYear = {};
		for (Polity& S : States)
		{
			auto A = StateDead.find(S.Id);
			if (A != StateDead.end() && std::accumulate(A->second.begin(), A->second.end(), 0.0) >= 5.0) S.LifeExpectancy = static_cast<float>(PeriodLife(A->second, StateAlive[S.Id]));
			else if (S.LifeExpectancy <= 0.0f) S.LifeExpectancy = static_cast<float>(LifeExpectancy); // Too few deaths yet: the world's figure.
			// Welfare: long lives, enough food, reading, a say in who rules, peace and fairness.
			const double Free = S.Gov == Democracy ? 1.0 : S.Gov == Republic ? 0.7 : S.Gov == Dictatorship ? 0.1 : 0.3;
			S.Welfare = static_cast<float>(std::clamp(0.3 * std::min(1.0, S.LifeExpectancy / 80.0) + 0.2 * std::min(1.0, 1.0 / std::max(0.2, static_cast<double>(S.Price))) +
				0.15 * S.Literacy + 0.15 * Free + 0.1 * (S.Enemy ? 0.0 : 1.0) + 0.1 / std::max(1.0f, S.Inequality), 0.0, 1.0));
		}
		StateDead.clear();
		if (NextRealMark < 0.0)
		{
			NextRealMark = 1e6;
			while (RealPopulation() >= NextRealMark) NextRealMark = NextRealMark < 1e9 ? NextRealMark * 10.0 : NextRealMark + 1e9;
		}
		for (const double Real = RealPopulation(); Real >= NextRealMark;)
		{
			char Buf[96];
			std::snprintf(Buf, sizeof(Buf), NextRealMark >= 1e9 ? "%.0f billion people in the world, on the real Earth's scale" : "%.0f million people in the world, on the real Earth's scale",
				NextRealMark >= 1e9 ? NextRealMark / 1e9 : NextRealMark / 1e6);
			AddEvent(Buf);
			NextRealMark = NextRealMark < 1e9 ? NextRealMark * 10.0 : NextRealMark + 1e9;
		}
		while (Enough && LifeExpectancy >= NextLifeMark)
		{
			AddEvent("People now live " + std::to_string(NextLifeMark) + " years on average");
			NextLifeMark += 10;
		}
	}

	// Once a year: states with writing open schools and, in their cities, libraries; once there are
	// universities, those too. Printing, then electricity, put a school within reach of every child.
	void Institutions(Polity& S)
	{
		static const int Writing = SkillNamed("writing"), Paper = SkillNamed("paper"), Printing = SkillNamed("printing"), Univ = SkillNamed("universities"),
			Power = SkillNamed("electricity");
		if (!Has(S.Known, Writing)) return;
		const std::string Name = StateName(S);
		// shortcut: the sim holds far fewer people than Earth did, so a school here stands for many; about 10 of the sim's pupils each.
		// A printing state that sees itself as a nation, or whose citizens rule, sends every child to a free school.
		if (!S.Compulsory && Has(S.Known, Printing) && S.Literacy > 0.2f && (S.Tier >= Nation || S.Gov == Republic || S.Gov == Democracy || S.Ideology == Nationalism) && Dice.Chance(0.02))
		{
			S.Compulsory = true;
			if (!AnyCompulsory || S.Tier >= Empire) AddEvent(Name + " makes school free and a duty for every child" + (AnyCompulsory ? "" : ", the first state to do so"));
			AnyCompulsory = true;
		}
		const int PerSchool = std::max(10, (Has(S.Known, Power) ? 10 : Has(S.Known, Printing) ? 20 : Has(S.Known, Paper) ? 100 : 300) / (S.Compulsory ? 2 : 1));
		if (S.Schools < S.Members / PerSchool && Dice.Chance(0.5))
		{
			if (!S.Schools && !AnySchool) AnySchool = true, AddEvent("The first school in the world opens in " + Name + ", teaching children to read and write");
			S.Schools += std::max(1, (S.Members / PerSchool - S.Schools) / (S.Compulsory ? 3 : 10)); // Part of the shortfall a year.
		}
		else if (S.Schools > S.Members / PerSchool + 1) --S.Schools; // Too few pupils left to keep it open.
		if (S.City && S.Libraries < std::max(1, S.Towns) && Dice.Chance(0.02))
		{
			if (!AnyLibrary) AnyLibrary = true, AddEvent("The first library in the world: " + PersonName(S.City) + " in " + Name + " keeps its writings");
			++S.Libraries;
		}
		if (S.City && Has(S.Known, Univ) && S.Universities < std::max(1, S.Towns / 3) && Dice.Chance(0.03))
		{
			if (!AnyUniversity) AnyUniversity = true, AddEvent("The first university in the world opens in the city of " + PersonName(S.City) + " in " + Name);
			++S.Universities;
		}
		if (S.Libraries) S.Written |= S.Known;
	}

	// Clerks, scribes and officials a state keeps for each band: none without writing, more with paper, printing and computers.
	static double OfficialsPerBand(SkillSet Known)
	{
		static const int Writing = SkillNamed("writing"), Paper = SkillNamed("paper"), Printing = SkillNamed("printing"), Computers = SkillNamed("computers");
		if (!Has(Known, Writing)) return 0.0;
		return 1.0 + (Has(Known, Paper) ? 1.0 : 0.0) + (Has(Known, Printing) ? 1.0 : 0.0) + (Has(Known, Computers) ? 2.0 : 0.0);
	}

	// Once a year: how a state is ruled changes. Kingdoms crown monarchs; nobles curb them; with
	// laws, money and readers, citizens choose their rulers; with printing, everyone does; and in a
	// long war or hard times a general may seize power, until the people take it back.
	void Politics(Polity& S, const Camp& Seat)
	{
		static const int LawSkill = SkillNamed("laws"), Money = SkillNamed("money"), Printing = SkillNamed("printing"), Writing = SkillNamed("writing");
		const uint8_t Was = S.Gov;
		const double Year = Eco->Years();
		const bool Free = S.Gov == Republic || S.Gov == Democracy;
		if (S.Gov == Chieftain && (S.Tier >= Kingdom || (S.City && Has(S.Known, Writing)))) S.Gov = Monarchy; // City-states crown kings too.
		else if (S.Gov == Monarchy && S.Inequality > 3.0f && !S.Laws.empty() && Dice.Chance(0.01)) S.Gov = Aristocracy;
		else if ((S.Gov == Monarchy || S.Gov == Aristocracy) && S.City && Has(S.Known, LawSkill) && Has(S.Known, Money) && Has(S.Known, Writing) &&
			S.Literacy > 0.1f && Dice.Chance((Has(S.Known, Printing) && S.Literacy > 0.4f ? 0.02 : 0.005) * (1.0 + static_cast<double>(S.Laws.size())))) // Readers of printed ideas want a say.
			S.Gov = Republic;
		else if (S.Gov == Republic && Has(S.Known, Printing) && S.Literacy > 0.5f && Dice.Chance(0.02)) S.Gov = Democracy;
		else if ((S.Gov == Monarchy || S.Gov == Chieftain) && S.Faith && HasHolyBook(S.Faith) && S.Secular < 0.1f && Dice.Chance(0.004)) S.Gov = Theocracy;
		else if (S.Gov == Theocracy && S.Secular > 0.4f && Dice.Chance(0.03)) S.Gov = Republic;
		else if (S.Gov == Dictatorship && Dice.Chance(S.Literacy > 0.6f ? 0.03 : 0.01)) S.Gov = S.Literacy > 0.6f ? Democracy : Monarchy;
		else if (S.Gov >= Monarchy && S.Gov != Dictatorship && Dice.Chance((S.WarYears > 3 ? 0.02 : 0.003) * (S.Gov == Democracy ? 0.3 : 1.0) * (S.Justice & 8 ? 0.5 : 1.0))) // A constitution makes coups harder.
		{
			S.Gov = Dictatorship;
			S.Coups += 1;
			// The general who takes power: the most trusted grown man or woman in the capital.
			const Npc* Strong = nullptr;
			for (int i : Seat.Members)
			{
				const Npc& P = Npcs[static_cast<size_t>(i)];
				if (P.Id != S.Ruler && P.AgeYears() >= 25.0 && P.AgeYears() < 60.0 && (!Strong || P.Reputation > Strong->Reputation)) Strong = &P;
			}
			if (Strong)
			{
				S.Ruler = Strong->Id, S.RulerName = Strong->Name, S.Rulers += 1;
				Remember(*Strong, "seized power over " + StateName(S));
			}
			if (S.Tier >= Kingdom) AddEvent((Strong ? PersonName(Strong->Name) + " seizes power in a coup: " : std::string("A coup: ")) + StateName(S) + " becomes a dictatorship");
		}
		S.Rule = S.Gov == Monarchy || S.Gov == Aristocracy || S.Gov == Chieftain ? 0 : 1;
		// Republics choose every few years, democracies every four.
		if (Free && Year - S.Elected >= (S.Gov == Democracy ? 4.0 : 5.0))
		{
			S.Elected = static_cast<int>(Year);
			const Npc* Best = nullptr;
			for (int i : Seat.Members)
			{
				const Npc& P = Npcs[static_cast<size_t>(i)];
				if (P.AgeYears() >= 30.0 && (!Best || P.Reputation > Best->Reputation)) Best = &P;
			}
			// The voters choose: the view most of them hold wins, and its most trusted holder leads.
			const std::array<int, 6> Votes = Views(S, true);
			const int Won = static_cast<int>(std::max_element(Votes.begin(), Votes.end()) - Votes.begin());
			const int Cast = std::accumulate(Votes.begin(), Votes.end(), 0);
			for (int i : Seat.Members)
			{
				const Npc& P = Npcs[static_cast<size_t>(i)];
				if (P.AgeYears() >= 30.0 && ViewOf(P) == Won && (!Best || ViewOf(*Best) != Won || P.Reputation > Best->Reputation)) Best = &P;
			}
			if (Best && Best->Id != S.Ruler) S.Ruler = Best->Id, S.RulerName = Best->Name, S.Rulers += 1, Remember(*Best, "was chosen to lead " + StateName(S));
			if (Cast > 0)
			{
				S.Ideology = static_cast<uint8_t>(Won);
				if (S.Tier >= Nation && Best)
					AddEvent(PersonName(Best->Name) + " wins the vote in " + StateName(S) + " for " + (Won ? IdeologyName(Won) : "the old ways") + ", with " +
						std::to_string(100 * Votes[static_cast<size_t>(Won)] / Cast) + "% of " + std::to_string(Cast) + " voters");
			}
		}
		// Where printing spreads news, people who disagree with their rulers march in the streets; tyrants crush them.
		static const int PrintingSkill = SkillNamed("printing");
		if (S.Tier >= Kingdom && Has(S.Known, PrintingSkill) && Dice.Chance(0.05))
		{
			const std::array<int, 6> All = Views(S, false);
			const int Total = std::accumulate(All.begin(), All.end(), 0);
			if (Total > 20 && All[S.Ideology] * 2 < Total)
			{
				++Protests;
				const int Most = static_cast<int>(std::max_element(All.begin(), All.end()) - All.begin());
				std::string T = "Crowds in " + StateName(S) + " march for " + (Most ? IdeologyName(Most) : std::string("the old ways")) + (S.Gov == Dictatorship ? "; soldiers fire on them" : "");
				if (S.Tier >= Empire || Protests == 1) AddEvent(T + (Protests == 1 ? ": the first mass protest" : ""));
				if (S.Gov == Dictatorship)
					for (int i : Seat.Members)
						if (Npc& P = Npcs[static_cast<size_t>(i)]; P.AgeYears() >= 18.0 && Dice.Chance(0.05)) P.Health = 0.0f;
			}
		}
		if (S.Gov == Was) return;
		const int Bit = 1 << S.Gov;
		std::string T = StateName(S) + " becomes a " + GovName(S.Gov);
		if (S.Gov == Aristocracy) T = "The nobles of " + StateName(S) + " take a share of power from its ruler";
		T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
		if (!(GovSeen & Bit)) GovSeen |= Bit, AddEvent("The first " + std::string(GovName(S.Gov)) + " in the world: " + T);
		else if (S.Tier >= Empire && S.Gov != Dictatorship) AddEvent(T);
	}

	// Once a year: once printing spreads ideas, a state's people take up a political idea from what
	// they live through, or from those they trade with. Unequal states under kings or dictators
	// whose people read may rise in revolution. Printed holy books split faiths (reformations),
	// missionaries carry the state's faith to its partners, and faith against faith starts holy wars.
	void Ideas(Polity& S, const Camp& Seat)
	{
		static const int Printing = SkillNamed("printing"), Factories = SkillNamed("factories");
		const std::string Name = StateName(S);
		if (Has(S.Known, Printing) && Dice.Chance(0.05))
		{
			uint8_t Idea = S.Ideology;
			if (Eco->Greenhouse() > 1.0 && Dice.Chance(0.2)) Idea = Environmentalism;
			else if (Has(S.Known, Factories) && S.Inequality > 4.0f) Idea = Socialism;
			else if (S.WarYears > 5 || S.Conquests > 3) Idea = Militarism;
			else if (S.Tier == Nation) Idea = Dice.Chance(0.5) ? Nationalism : Liberalism;
			else if (S.Literacy > 0.3f) Idea = Liberalism;
			for (uint32_t P : S.Partners) // Ideas travel with trade.
				if (const Polity* T = StateById(P); T && T->Ideology && Dice.Chance(0.2)) Idea = T->Ideology;
			if (Idea != S.Ideology)
			{
				S.Ideology = Idea;
				const int Bit = 1 << Idea;
				if (!(IdeasSeen & Bit)) IdeasSeen |= Bit, AddEvent("A new idea spreads in " + Name + ": " + IdeologyName(Idea));
			}
		}
		// Revolution: the people overthrow those who rule them.
		const bool Unfree = S.Gov == Monarchy || S.Gov == Aristocracy || S.Gov == Dictatorship;
		if (Unfree && (S.Ideology == Liberalism || S.Ideology == Socialism || S.Ideology == Nationalism) && S.Literacy > 0.3f && S.Inequality > 3.0f && Dice.Chance(0.02))
			Revolt(S, Seat, nullptr);
		// Reformation: readers of printed holy books break with the state's faith.
		if (S.Faith && Has(S.Known, Printing) && S.Literacy > 0.2f && S.Bands >= 10 && Dice.Chance(0.003))
		{
			int Left = 0;
			for (Camp& C : Camps)
				if (C.State == S.Id && C.Id != S.Capital && Dice.Chance(0.3))
				{
					auto F = std::find(C.Faith.begin(), C.Faith.end(), S.Faith);
					if (F != C.Faith.end()) C.Faith.erase(F), ++Left;
				}
			if (Left) ++Reformations, AddEvent("A reformation in " + Name + ": " + std::to_string(Left) + " bands break with its state faith");
		}
		// Missionaries carry the faith along the trade routes.
		if (S.Faith)
			for (uint32_t P : S.Partners)
				if (Polity* T = StateById(P); T && T->Faith != S.Faith && T->Secular < 0.5f && Dice.Chance(HasHolyBook(S.Faith) ? 0.06 : 0.03))
				{
					auto It = CampSlots.find(T->Capital);
					if (It == CampSlots.end()) continue;
					Camp& Them = Camps[static_cast<size_t>(It->second)];
					if (Them.Faith.size() < 3 && !Shares(Them, S.Faith)) Them.Faith.push_back(S.Faith);
					if (!T->Faith || Dice.Chance(0.2))
					{
						T->Faith = S.Faith, ++Conversions;
						if (T->Tier >= Kingdom || !AnyMission) AddEvent("Missionaries from " + Name + " convert " + StateName(*T) + " to its faith");
						AnyMission = true;
					}
				}
		// Holy war against a neighbour of another faith.
		if (S.Faith && !S.Enemy && S.Tier >= Kingdom && S.Secular < 0.3f && Dice.Chance(0.01))
			if (Polity* O = NearestOther(S); O && O->Faith && O->Faith != S.Faith && !O->Enemy && !Deterred(S, *O) && std::find(S.Allies.begin(), S.Allies.end(), O->Id) == S.Allies.end())
			{
				++HolyWars, AddEvent("A holy war: " + Name + " fights " + StateName(*O) + " over their gods");
				StartWar(S, *O);
			}
		// A state faith may force bands of other faiths to give theirs up, until readers or liberal
		// ideas win freedom of worship.
		if (S.Faith && !S.Tolerant && (S.Secular > 0.3f || S.Ideology == Liberalism || (S.Justice & 8)) && Dice.Chance(0.05))
		{
			S.Tolerant = true;
			if (!AnyTolerance || S.Tier >= Empire) AddEvent(Name + " grants freedom of worship to all its people" + (AnyTolerance ? "" : ", the first state to do so"));
			AnyTolerance = true;
		}
		if (S.Faith && !S.Tolerant && S.Secular < 0.3f && (S.Gov == Theocracy || S.Tier >= Kingdom) && Dice.Chance(S.Gov == Theocracy ? 0.1 : 0.02))
		{
			int Forced = 0;
			for (Camp& C : Camps)
				if (C.State == S.Id && !C.Faith.empty() && !Shares(C, S.Faith) && Forced < 3 && Dice.Chance(0.3)) C.Faith.assign(1, S.Faith), ++Forced;
			if (Forced && (Persecuted == 0 || S.Tier >= Empire)) AddEvent(Name + " forces " + std::to_string(Forced) + " bands of other faiths to take up its own" + (Persecuted ? "" : ": the first persecution"));
			Persecuted += Forced;
		}
	}

	// Once a year: a state with a city and spare wealth begins a style of its own, in what its people
	// can make (statues with metal tools, painting, music, then plays, novels, films and records);
	// styles travel along trade routes, and a state that takes up another's adds to its fame.
	void Arts(Polity& S, const Camp& Seat)
	{
		static const int Bronze = SkillNamed("bronze"), Writing = SkillNamed("writing"), Printing = SkillNamed("printing"), Electricity = SkillNamed("electricity"),
			Pottery = SkillNamed("pottery");
		uint8_t Kind = 0;
		if (Has(S.Known, Electricity)) Kind = Dice.Chance(0.5) ? 6 : 7;
		else if (Has(S.Known, Printing)) Kind = Dice.Chance(0.5) ? 5 : 3;
		else if (Has(S.Known, Writing)) Kind = Dice.Chance(0.5) ? 4 : 2;
		else if (Has(S.Known, Bronze) || Has(S.Known, Pottery)) Kind = 1;
		// New means of making things bring new styles, and now and then a school breaks from the old one (Impressionists, Cubists).
		const bool Fresh = !S.Style || (Kind > S.Art && Dice.Chance(0.1)) || Dice.Chance(0.01);
		if (S.City && Fresh && S.Treasury > 500.0f && Dice.Chance(S.Literacy > 0.2f ? 0.05 : 0.02))
		{
			S.Style = static_cast<uint16_t>(Seat.Words[(S.Id + ArtStyles) % kWords] * 37u + S.Id + 1u);
			S.Art = std::max(S.Art, Kind);
			S.Fame += 1.0f; // Its own makers hold to it for a while.
			++ArtStyles;
			const int Bit = 1 << S.Art;
			if (!(ArtsSeen & Bit) || S.Tier >= Empire)
			{
				std::string T = "A new style of " + std::string(ArtName(S.Art)) + ", " + PersonName(S.Style) + ", begins in " + StateName(S) + (ArtsSeen & Bit ? "" : ": the first of its kind");
				AddEvent(T);
			}
			ArtsSeen |= Bit;
		}
		for (uint32_t P : S.Partners)
			if (const Polity* T = StateById(P); T && T->Style && T->Style != S.Style && T->Art >= S.Art && T->Fame > S.Fame + 1.0f && Dice.Chance(0.02)) // Only a more famous style wins over a people's own.
			{
				S.Style = T->Style, S.Art = T->Art;
				if (Polity* Maker = StateById(P)) Maker->Fame += 1.0f;
			}
		S.Fame *= 0.99f;
	}
public:
	// What a state burns per head, with the treaty's cuts.
	static double StateFuelPerHead(const Polity& S) { return FuelPerHead(S.Known) * (S.Treaty ? 0.6 : 1.0); }
	int TreatyStates() const { return static_cast<int>(std::count_if(States.begin(), States.end(), [](const Polity& S) { return S.Treaty; })); }
	// Share of industry's power that comes from clean sources (sun, atoms, dams, the treaty's cuts), weighted by people.
	double CleanEnergyShare() const
	{
		static const SkillSet Dirty = [] { SkillSet M = 0; for (const char* N : {"steam engines", "factories", "railways", "engines", "electricity", "flight", "computers"}) M |= SkillSet(1) << SkillNamed(N); return M; }();
		double Burnt = 0.0, Could = 0.0;
		for (const Polity& S : States)
			if (const double Full = FuelPerHead(S.Known & Dirty); Full > 0.0) Burnt += S.RealPeople * StateFuelPerHead(S), Could += S.RealPeople * Full;
		return Could > 0.0 ? 1.0 - Burnt / Could : 0.0;
	}
	// How far a state's rule reaches from its capital: roads, then railways and motor roads move
	// soldiers and officials faster, and the telegraph carries orders at once.
	static double StateReachKm(const Polity& S)
	{
		static const int Roads = SkillNamed("roads"), Rail = SkillNamed("railways"), Engines = SkillNamed("engines"), Telegraph = SkillNamed("telegraph");
		return ReachKm(S.Tier, Has(S.Known, Roads)) * (Has(S.Known, Rail) ? 2.0 : 1.0) * (Has(S.Known, Engines) ? 1.5 : 1.0) * (Has(S.Known, Telegraph) ? 1.3 : 1.0);
	}
	// States that can use a skill (railways, flight, the telegraph...).
	int StatesUsing(const char* Skill) const
	{
		const int K = SkillNamed(Skill);
		return K < 0 ? 0 : static_cast<int>(std::count_if(States.begin(), States.end(), [K](const Polity& S) { return Has(S.Known, K); }));
	}
	int FaminesSoFar() const { return FaminesAll; }
	int CrashesSoFar() const { return CrashesAll; }
	int HyperinflationsSoFar() const { return Hyperinflations; }
	int MarketStates() const { int N = 0; for (const Polity& S : States) N += S.Market > 0.0f; return N; }
	// Mean yearly rise in prices across states with money, as a fraction (0.03 = 3%).
	float WorldInflation() const
	{
		double Sum = 0.0; int N = 0;
		for (const Polity& S : States)
			if (S.Coins > 0.0) Sum += S.Inflation, ++N;
		return N ? static_cast<float>(Sum / N) : 0.0f;
	}
	double FamineReliefKg() const { return ReliefKg; }
	int WorldGamesHeld() const { return WorldGames; }
	int StatesWithRights(int R) const { return static_cast<int>(std::count_if(States.begin(), States.end(), [R](const Polity& S) { return S.Rights >= R; })); }
	long long CrimesSoFar() const { return Crimes; }
	long long ExecutionsSoFar() const { return Executions; }
	int ConstitutionStates() const { int N = 0; for (const Polity& S : States) N += (S.Justice & 8) != 0; return N; }
	int NoDeathPenaltyStates() const { int N = 0; for (const Polity& S : States) N += S.NoDeathPenalty; return N; }
	bool HasWorldCourt() const { return WorldCourt > 0.0; }
	long long CrimeDeaths() const { return CrimeDead; }
	// Crimes a year per 1,000 people in states, on average.
	double WorldCrimeRate() const
	{
		double R = 0.0, N = 0.0;
		for (const Polity& S : States) R += S.CrimeRate * S.Members, N += S.Members;
		return N > 0.0 ? R / N : 0.0;
	}
	int ParksMade() const { int N = 0; for (const Polity& S : States) N += S.Parks; return N; }
	int ArtStylesSoFar() const { return ArtStyles; }
	int ArtStylesInUse() const
	{
		std::vector<uint16_t> Used;
		for (const Polity& S : States)
			if (S.Style) Used.push_back(S.Style);
		std::sort(Used.begin(), Used.end());
		return static_cast<int>(std::unique(Used.begin(), Used.end()) - Used.begin());
	}

private:
	// A new ruler: a child of the old one carries on the house; anyone else founds a new one. In a
	// monarchy whose house dies out, a state joined to it by marriage may claim the throne by war.
	void Succeed(Polity& S, const Npc* Next, uint32_t Old)
	{
		if (S.Tier < Kingdom || !Next) return;
		const bool Child = Old && (Next->Mother == Old || Next->Father == Old);
		if (Child && S.House) return;
		const uint16_t Was = S.House;
		S.House = Next->Name, S.HouseFrom = S.Rulers;
		++Dynasties;
		if (Was && S.Tier >= Empire) AddEvent("The house of " + PersonName(Was) + " ends in " + StateName(S) + "; the house of " + PersonName(S.House) + " begins");
		const bool Crowned = S.Gov == Monarchy || S.Gov == Aristocracy;
		if (Was && Crowned && S.Wed)
			if (Polity* W = StateById(S.Wed); W && !W->Enemy && !S.Enemy && Dice.Chance(0.3))
			{
				++SuccessionWars;
				AddEvent("A war of succession: " + StateName(*W) + ", joined by marriage to the old house, claims the throne of " + StateName(S));
				StartWar(*W, S);
			}
	}

	// Once a year: crowned rulers marry their children into a neighbouring crowned house, binding
	// the two states as allies.
	void RoyalMarriage(Polity& S)
	{
		if (S.Wed)
			if (const Polity* W = StateById(S.Wed); !W || W->Enemy == S.Id) S.Wed = 0;
		const bool Crowned = S.Gov == Monarchy || S.Gov == Aristocracy;
		if (!Crowned || S.Wed || S.Enemy || S.Tier < Kingdom || !Dice.Chance(0.02)) return;
		Polity* O = NearestOther(S);
		if (!O || O->Wed || O->Enemy || O->Tier < Kingdom || (O->Gov != Monarchy && O->Gov != Aristocracy)) return;
		S.Wed = O->Id, O->Wed = S.Id;
		if (std::find(S.Allies.begin(), S.Allies.end(), O->Id) == S.Allies.end()) S.Allies.push_back(O->Id), O->Allies.push_back(S.Id);
		if (RoyalWeddings++ == 0 || S.Tier >= Empire || O->Tier >= Empire)
			AddEvent("A royal wedding joins the rulers of " + StateName(S) + " and " + StateName(*O) + (RoyalWeddings == 1 ? ", the first marriage between two states" : ""));
	}

	// Once a year: from a state in famine, at war or living badly, a band may move to a trading
	// partner that lives far better, settling near its capital and joining it, keeping its own
	// tongue (a diaspora) until the words mix.
	void Migrate(Polity& S)
	{
		const bool Pushed = S.Price > 2.0f || S.Enemy || S.Welfare < 0.2f;
		if (!Pushed || S.Bands < 3 || !Dice.Chance(0.2)) return;
		for (uint32_t P : S.Partners)
		{
			const Polity* T = StateById(P);
			if (!T || T->Enemy == S.Id || T->Welfare < S.Welfare + 0.2f || !Dice.Chance(0.3)) continue;
			for (size_t c = 0; c < Camps.size(); ++c)
			{
				Camp& C = Camps[c];
				if (C.State != S.Id || C.Id == S.Capital || C.Members.empty() || !Dice.Chance(0.1)) continue;
				const double La = T->Lat + Dice.Range(-0.5, 0.5), Lo = T->Lon + Dice.Range(-0.5, 0.5);
				if (!LivableFor(C.Kind, La, Lo, Fishes(C))) continue;
				GridRemove(static_cast<int>(c));
				C.Lat = La, C.Lon = Lo, C.DaysHere = 0;
				GridAdd(static_cast<int>(c));
				C.State = T->Id, S.LastLoss = 4;
				Migrants += static_cast<long long>(C.Members.size());
				if (!AnyMigration || (T->Tier >= Empire && Dice.Chance(0.05)))
					AddEvent("A band leaves " + StateName(S) + " for a better life in " + StateName(*T) + (AnyMigration ? "" : ", the first to move to another land by choice"));
				AnyMigration = true;
				break;
			}
			break;
		}
	}

	// Once a year: a state that can build rockets goes step by step into space; the first of each
	// step is history, and two rival states racing for the same step make a space race.
	void SpaceRace(Polity& S)
	{
		static const int Sats = SkillNamed("satellites"), Flight = SkillNamed("space flight"), Moon = SkillNamed("landing on the moon"), Settle = SkillNamed("settling other worlds");
		const int Skills[] = {Sats, Flight, Moon, Settle};
		if (S.Orbit >= 4 || !Has(S.Known, Skills[S.Orbit]) || !Dice.Chance(0.2 * std::max(0.2f, S.Literacy))) return;
		const int Step = ++S.Orbit;
		const int Bit = 1 << Step;
		static const char* Firsts[] = {"", " puts the first satellite in orbit", " sends the first person into space", " lands the first people on the moon", " sends the first settlers to another world"};
		if (!(SpaceSeen & Bit)) AddEvent(StateName(S) + Firsts[Step]);
		else if (!AnySpaceRace)
			for (const Polity& O : States)
				if (O.Id != S.Id && O.Orbit >= Step && (O.Enemy == S.Id || std::find(S.Allies.begin(), S.Allies.end(), O.Id) == S.Allies.end()))
				{
					AnySpaceRace = true;
					AddEvent("A space race: " + StateName(S) + " matches " + StateName(O) + ", " + SpaceStepName(Step));
					break;
				}
		SpaceSeen |= Bit;
	}

	// Once a year: a state's people take up the sport their way of life allows (races and wrestling,
	// ball games in villages, horse and chariot races, team games with written rules in printing
	// cities, motor racing), shown at its festivals.
	void Sports(Polity& S)
	{
		static const int Villages = SkillNamed("villages"), Herding = SkillNamed("herding"), Wheel = SkillNamed("the wheel"), Printing = SkillNamed("printing"),
			Engines = SkillNamed("engines");
		uint8_t Best = 1;
		if (Has(S.Known, Villages)) Best = 2;
		if (Has(S.Known, Herding)) Best = 3;
		if (Has(S.Known, Wheel) && S.Tier >= Kingdom) Best = 4;
		if (Has(S.Known, Printing) && S.City) Best = 5;
		if (Has(S.Known, Engines)) Best = 6;
		if (Best == S.Sport || !Dice.Chance(S.Festival ? 0.1 : 0.03)) return;
		S.Sport = Best;
		const int Bit = 1 << Best;
		if (!(SportsSeen & Bit)) AddEvent("The people of " + StateName(S) + " begin to play " + SportName(Best) + ", the first anywhere");
		SportsSeen |= Bit;
	}

	// Every four years once the league of nations meets: the world games, held in the capital of a
	// league member; the state with the most people and best fed wins most.
	void HoldWorldGames()
	{
		if (LeagueYear <= 0.0 || Eco->Years() - LastGames < 4.0) return;
		std::vector<Polity*> Members;
		for (Polity& S : States)
			if (InLeague(S) && S.City && S.Sport) Members.push_back(&S);
		if (Members.size() < 3) return;
		LastGames = Eco->Years(), ++WorldGames;
		Polity& Host = *Members[Dice.Next() % Members.size()];
		Polity* Winner = Members.front();
		double Top = -1.0;
		for (Polity* S : Members)
			if (const double Score = S->Members * (0.5 + S->Welfare) * Dice.Range(0.7, 1.3); Score > Top) Top = Score, Winner = S;
		++Winner->Medals;
		if (WorldGames == 1 || WorldGames % 10 == 0)
			AddEvent("The world games" + (WorldGames == 1 ? std::string(", the first ever,") : " (number " + std::to_string(WorldGames) + ")") + " are held in the city of " +
				PersonName(Host.City) + "; " + StateName(*Winner) + " wins the most");
	}

	// Once a year: a kingdom settles its marriage custom (where a few are very rich, rich men take
	// several wives); then, with laws, readers and freedom, women win the right to own, to be
	// schooled and to vote, step by step, while priests' rule holds them back.
	void Family(Polity& S)
	{
		static const int Money = SkillNamed("money"), Printing = SkillNamed("printing");
		const std::string Name = StateName(S);
		auto Note = [&](int Bit, const std::string& Text) { if (!(FamilySeen & Bit) || S.Tier >= Empire) AddEvent(Text + (FamilySeen & Bit ? "" : ", the first state to do so")); FamilySeen |= Bit; };
		if (!S.Marriage && S.Tier >= Kingdom && Dice.Chance(0.1))
		{
			S.Marriage = Dice.Chance(0.02) ? 3 : S.Inequality > 3.0f ? 2 : 1;
			Note(1 << S.Marriage, "In " + Name + " the custom is set: " + MarriageName(S.Marriage));
		}
		if (S.Marriage >= 2 && S.Rights >= 2 && Dice.Chance(0.05)) S.Marriage = 1, Note(1 << 1, Name + " allows one husband and one wife only");
		const bool Free = S.Gov == Republic || S.Gov == Democracy;
		uint8_t Next = S.Rights;
		if (S.Rights == 0 && !S.Laws.empty() && Has(S.Known, Money) && Dice.Chance(0.01)) Next = 1;
		else if (S.Rights == 1 && S.Gov != Theocracy && Has(S.Known, Printing) && S.Literacy > 0.3f && Dice.Chance(0.03)) Next = 2;
		else if (S.Rights == 2 && Free && (S.Ideology == Liberalism || S.Ideology == Socialism) && Dice.Chance(0.05)) Next = 3;
		if (Next != S.Rights) S.Rights = Next, Note(16 << Next, "In " + Name + ", " + RightsName(Next));
	}

	// Once a year: crime. Want, unfairness and crowded towns breed theft and killing; courts (once a
	// state has laws and writing), police (once its cities have printing and officials) and prisons
	// hold it down, and so does living well.
	void Crime(Polity& S)
	{
		static const int Writing = SkillNamed("writing"), Printing = SkillNamed("printing");
		uint8_t J = 0;
		if (!S.Laws.empty() && Has(S.Known, Writing)) J |= 1;
		if ((J & 1) && S.City && Has(S.Known, Printing) && OfficialsPerBand(S.Known) > 0.0) J |= 2;
		if ((J & 1) && S.City && S.Towns >= 2) J |= 4;
		if ((J & 1) && (S.Gov == Republic || S.Gov == Democracy)) J |= 8;
		if ((J & 8) && S.Gov == Democracy && Has(S.Known, Printing)) J |= 16;
		static const char* Firsts[] = {"The first court of law sits in ", "The first police keep the peace in the cities of ", "The first prison is built in ",
			"The first written constitution binds the rulers of ", "Juries of citizens and rights for the accused begin in "};
		for (int b = 0; b < 5; ++b)
			if ((J & (1 << b)) && !(JusticeSeen & (1 << b))) AddEvent(Firsts[b] + StateName(S));
		JusticeSeen |= J, S.Justice = J;
		const double Towns = S.Members > 0 ? static_cast<double>(S.CityPeople) / S.Members : 0.0;
		double Rate = 2.0 * std::min(3.0, static_cast<double>(S.Inequality)) / 1.5 * (S.Price > 1.3f ? 1.5 : 1.0) * (1.0 + Towns);
		Rate *= (MoralGods(S) ? 0.85 : 1.0) * ((J & 1) ? 0.7 : 1.0) * ((J & 2) ? 0.6 : 1.0) * ((J & 4) ? 0.85 : 1.0) * (1.0 - 0.3 * S.Welfare);
		S.CrimeRate = static_cast<float>(Rate);
		const double Count = Rate * S.Members / 1000.0;
		Crimes += static_cast<long long>(Count + Dice.Uniform());
		// About one crime in thirty is a killing.
		int Kill = static_cast<int>(Count / 30.0 + Dice.Uniform());
		// Courts put some killers to death, until rights and readers turn the people against it.
		if ((J & 16) && !S.NoDeathPenalty && S.Literacy > 0.6f && Dice.Chance(0.02))
		{
			S.NoDeathPenalty = true;
			if (!AnyAbolishedDeath || S.Tier >= Empire) AddEvent(StateName(S) + " ends the death penalty" + (AnyAbolishedDeath ? "" : ", the first state to do so"));
			AnyAbolishedDeath = true;
		}
		if ((J & 1) && !S.NoDeathPenalty) Executions += static_cast<long long>(Kill * 0.3 + Dice.Uniform());
		for (Camp& C : Camps)
		{
			if (Kill <= 0) break;
			if (C.State != S.Id || C.Members.empty() || !Dice.Chance(0.2)) continue;
			Npc& P = Npcs[static_cast<size_t>(C.Members[Dice.Next() % C.Members.size()])];
			if (P.Health > 0.0f && P.AgeYears() >= 14.0) P.Health = 0.0f, ++CrimeDead, --Kill;
		}
	}

	// Once a year: a state whose people care for the land, or whose scholars see the wild animals
	// going, sets land aside as parks, about one for every ten bands; its hunters take less there.
	void Nature(Polity& S)
	{
		const int Species = static_cast<int>(Eco->GetSpecies().size());
		const bool Losing = Eco->SpeciesAliveCount() < Species * 9 / 10;
		const bool Cares = S.Ideology == Environmentalism || (S.Universities && S.Literacy > 0.5f && Losing);
		if (!Cares || S.Parks >= std::max(1, S.Bands / 10) || !Dice.Chance(0.05)) return;
		++S.Parks;
		if (!AnyPark || (S.Parks == 1 && S.Tier >= Empire))
			AddEvent(StateName(S) + " sets wild land aside as a park, closed to hunters and fields" + (AnyPark ? "" : ": the first in the world"));
		AnyPark = true;
	}
	// How much a band's hunters take, against the old way: less in states with parks.
	double HuntShare(const Camp& C) const
	{
		const Polity* S = C.State ? StateById(C.State) : nullptr;
		return S && S->Parks ? 1.0 - 0.6 * std::min(1.0, 10.0 * S->Parks / std::max(1, S->Bands)) : 1.0;
	}

	bool HasHolyBook(uint32_t Faith) const { return std::find(HolyBooks.begin(), HolyBooks.end(), Faith) != HolyBooks.end(); }

	// Once a year: a state that writes puts its faith's teachings in a holy book (which then
	// travels twice as well with missionaries). Where people read, study and choose their rulers,
	// faith slowly loosens: bands drop their beliefs, and in time the state stops having one.
	// Big gods: once a kingdom holds about a million people (on the real scale), strangers must trust
	// strangers, and its faith comes to hold that the gods watch and judge every deed. Fewer crimes and
	// revolts follow (moralizing gods appear in the record after societies reach about that size).
	static bool MoralGods(const Polity& S) { return S.Faith && S.Tier >= Kingdom && S.RealPeople >= 1.0e6 && S.Secular < 0.5f; }
	// Customs: set at founding from how the state is ruled and its founders' ways; who rules and how strangers
	// are met drift toward how it is really run, and a kingdom's change of heart goes in the history book.
	static uint8_t NaturalRule(const Polity& S)
	{
		switch (S.Gov)
		{
		case Monarchy: return S.House ? 1 : S.Inequality > 2.5f ? 2 : MoralGods(S) ? 4 : 1;
		case Aristocracy: return 2;
		case Republic:
		case Democracy: return 5;
		case Dictatorship: return 3;
		case Theocracy: return 4;
		default: // A chieftain's people: the rich, the warlike or the devout put their own in charge; otherwise the elders lead.
			return S.Inequality > 2.0f ? 2 : (S.Enemy || S.Conquests > 0) ? 3 : (MoralGods(S) || (S.Faith && S.Monuments > 0)) ? 4 : 0;
		}
	}
	// Strangers: slavers enslave them; traders and the tolerant welcome them; those who know mostly war drive them off.
	static uint8_t NaturalStrangers(const Polity& S)
	{
		if (S.Slavery) return 2;
		const size_t Trade = S.Partners.size() + (S.Tolerant ? 2 : 0);
		const int War = (S.Enemy ? 2 : 0) + S.Conquests;
		return Trade > static_cast<size_t>(War) + 1 ? 0 : War > 0 || Trade == 0 ? 1 : 0;
	}
	// The dead, by land and wealth: rich rulers with monuments heap tombs with gold; peoples of the cold north
	// bury their dead; others follow their founders' own way.
	static uint8_t NaturalDead(const Polity& S, const Camp& Seat)
	{
		if (S.Monuments > 0 && S.Inequality > 2.0f) return 2;
		if (std::abs(S.Lat) > 50.0) return 0;
		return static_cast<uint8_t>((Seat.Words[4] + Seat.Words[6]) % 5);
	}
	void Customs(Polity& S, const Camp& Seat)
	{
		if (!S.Customs)
		{
			S.Customs = true, S.RuleBy = NaturalRule(S), S.Strangers = NaturalStrangers(S);
			S.Dead = NaturalDead(S, Seat);
			if (S.Tier >= Kingdom && Eco->Years() - S.Founded < 5.0) Rises(S); // Born a kingdom (a break-away, or a conquest's heir).
			return;
		}
		auto Shift = [&](uint8_t& Field, int Kind, uint8_t Want)
		{
			if (Field == Want || !Dice.Chance(0.02)) return;
			Field = Want;
			if (S.Tier >= Kingdom) AddHistory(HistoryEntry::GreatEvent, 3.0f, StateName(S) + " comes to believe that " + CustomText(Kind, Want));
		};
		Shift(S.RuleBy, 0, NaturalRule(S));
		Shift(S.Strangers, 2, NaturalStrangers(S));
		if (Dice.Chance(0.2)) Shift(S.Dead, 1, NaturalDead(S, Seat)); // Ways with the dead change slowest.
	}
	void Rises(const Polity& S)
	{
		AddHistory(HistoryEntry::CultureRises, 6.0f, StateName(S) + " rises. Its people hold that " + std::string(CustomText(0, S.RuleBy)) + ", that " +
			CustomText(1, S.Dead) + ", and that " + CustomText(2, S.Strangers));
	}
	std::string GodsFact(uint32_t Faith) const
	{
		const BeliefRecord& B = BeliefLog[Faith - 1];
		std::string T = BeliefGloss(B.Subject, B.Claim, B.Practice);
		if (!T.empty()) T[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(T[0])));
		return T;
	}
	void LeaveRelic(const Polity& S, uint8_t Kind, uint8_t FactKind, uint8_t Value, const std::string& Fact)
	{
		if (Relics.size() >= 50000) return; // shortcut: a cap on memory; raise it if long runs fill it.
		Relic R;
		R.Made = Eco->Years(), R.Lat = S.Lat, R.Lon = S.Lon, R.Culture = StateName(S);
		if (R.Lat == 0.0 && R.Lon == 0.0) // A state whose capital wasn't placed this year: find the capital's camp.
			for (const Camp& C : Camps)
				if (C.Id == S.Capital) R.Lat = C.Lat, R.Lon = C.Lon;
		if (R.Lat == 0.0 && R.Lon == 0.0) return;
		R.Kind = Kind, R.FactKind = FactKind, R.Value = Value, R.Fact = Fact, R.From = S.Id;
		Relics.push_back(R);
		if (S.Tier >= Empire) AddHistory(HistoryEntry::ArtifactLeft, 1.5f, R.Culture + " leaves " + RelicName(Kind) + RelicShows(R));
	}
	static std::string LandOf(double Lat, double Lon)
	{
		static const char* Lands[6] = {"Africa", "Asia", "Europe", "Australia", "the Americas", "a far land"};
		return Lands[std::clamp(RegionOf(Lat, Lon), 0, 5)];
	}
	static std::string RelicShows(const Relic& R)
	{
		return R.FactKind == 4 ? " carved with its law: " + R.Fact : R.FactKind == 3 ? " telling that " + R.Fact : " showing that " + R.Fact;
	}
	// Once a year: buried relics may be lost forever (the sea rises over them, sand, rot, war), or found by
	// people living near: by chance, by farmers' ploughs, or by scholars digging on purpose. Finders may read
	// them wrongly, and a kingdom may take up the belief it read.
	void Unearth()
	{
		static const int Letters = SkillNamed("writing"), Farming = SkillNamed("farming");
		const double Now = Eco->Years();
		for (Relic& R : Relics)
		{
			if (R.State != Relic::Buried || StateById(R.From)) continue; // Still standing and cared for while its people live.
			std::string Cause;
			const double Decay = R.Kind == 4 ? 1.0 / 300.0 : R.Kind == 2 ? 1.0 / 10000.0 : R.Kind == 0 ? 1.0 / 20000.0 : 1.0 / 40000.0;
			if (!Eco->IsLand(R.Lat, R.Lon)) Cause = "swallowed by the rising sea";
			else if (Dice.Chance(Decay)) Cause = std::abs(R.Lat) > 15.0 && std::abs(R.Lat) < 35.0 ? "buried forever under drifting sand" : R.Kind == 4 ? "rotted away to nothing" : "crumbled to dust with age";
			else
				for (int N : CampSlotsNear(R.Lat, R.Lon, 40.0))
				{
					const Camp& C = Camps[static_cast<size_t>(N)];
					if (C.Members.empty()) continue;
					Polity* Home = C.State ? StateById(C.State) : nullptr;
					if (Home && Home->Enemy && Dice.Chance(0.002)) Cause = "smashed in war";
					else if (Dice.Chance(0.0002 * (Has(C.Known, Farming) ? 2.0 : 1.0) * (Home && Home->Universities ? 10.0 : 1.0)))
					{
						R.State = Relic::Found, R.When = Now, R.Seen = true;
						R.By = Home ? StateName(*Home) : "a band that calls its land " + LandName(C, RegionOf(C.Lat, C.Lon));
						const bool Reads = Has(C.Known, Letters);
						if (!Reads && (R.Kind == 2 || R.Kind == 3) && Dice.Chance(0.5))
						{
							Cause = "looted and melted down by " + R.By;
							break;
						}
						const bool Right = Dice.Chance(0.3 + (Reads ? 0.4 : 0.0) + (Home && Home->Universities ? 0.25 : 0.0));
						R.Misread = !Right;
						if (Right) R.Reading = R.Fact;
						else if (R.FactKind <= 2)
						{
							const int Count = CustomCount(R.FactKind);
							R.Reading = CustomText(R.FactKind, static_cast<int>((R.Value + 1 + Dice.Next() % static_cast<uint64_t>(Count - 1)) % static_cast<uint64_t>(Count)));
						}
						const int Later = static_cast<int>(Now - R.Made);
						AddHistory(HistoryEntry::ArtifactFound, 3.0f + (Later > 1000 ? 1.0f : 0.0f) + (Later > 10000 ? 1.0f : 0.0f),
							R.By + " find " + RelicName(R.Kind) + " left by " + R.Culture + " " + std::to_string(Later) + " years before" +
								(R.Reading.empty() ? ", but can make no sense of it" : Right ? ", and read it rightly: " + R.Culture + " held that " + R.Reading
																			   : ", and wrongly take it to show that " + R.Culture + " held that " + R.Reading));
						// A lost custom revived.
						if (Home && Home->Tier >= Kingdom && R.FactKind <= 2 && !R.Reading.empty() && Dice.Chance(0.15))
						{
							uint8_t& Field = R.FactKind == 0 ? Home->RuleBy : R.FactKind == 1 ? Home->Dead : Home->Strangers;
							for (int v = 0; v < CustomCount(R.FactKind); ++v)
								if (R.Reading == CustomText(R.FactKind, v) && Field != v)
								{
									Field = static_cast<uint8_t>(v);
									AddHistory(HistoryEntry::IdeaRevived, 5.0f, "Moved by what they found, " + StateName(*Home) + " takes up the long-lost belief that " + R.Reading);
								}
						}
					}
					break;
				}
			if (Cause.empty()) continue;
			R.State = Relic::Destroyed, R.When = Now, R.Cause = Cause;
			R.LastProof = std::none_of(Relics.begin(), Relics.end(), [&R](const Relic& O) { return &O != &R && O.State != Relic::Destroyed && O.Culture == R.Culture && O.Fact == R.Fact; });
			std::string T = RelicName(R.Kind) + std::string(" of ") + R.Culture + (R.Kind == 2 || R.Kind == 5 ? " are " : " is ") + Cause;
			AddHistory(HistoryEntry::ArtifactLost, R.LastProof ? 5.5f : 1.5f, T + (R.LastProof ? "; nothing left in the world remembers that " + R.Culture + " held that " + R.Fact : ""));
		}
	}
	static std::string NeverKnow(const Relic& R)
	{
		if (R.FactKind == 4) return std::string(R.LastProof ? "No one will ever again read" : "Only copies elsewhere still keep") + " the law " + R.Culture + " lived by: " + R.Fact + ".";
		return R.LastProof ? "No one will ever learn that " + R.Culture + " held that " + R.Fact + "." : "Other remains still tell that " + R.Culture + " held that " + R.Fact + ".";
	}
	std::string AgoText(double SimYear) const
	{
		const long long Ago = std::llround(Eco->YearsAgo() + Eco->Years() - SimYear);
		return Ago > 0 ? std::to_string(Ago) + " years ago" : Ago == 0 ? std::string("in our own time") : std::to_string(-Ago) + " years after our time";
	}
	void Faiths(Polity& S)
	{
		if (!AnyMoralGods && MoralGods(S))
			AnyMoralGods = true, AddEvent("The people of " + StateName(S) + " come to believe their gods watch and judge every deed: the first moralizing gods");
		static const int Letters = SkillNamed("writing"), Printing = SkillNamed("printing");
		const std::string Name = StateName(S);
		if (S.Faith && S.Faith <= BeliefLog.size() && Has(S.Known, Letters) && !HasHolyBook(S.Faith) && Dice.Chance(0.05))
		{
			const BeliefRecord& B = BeliefLog[S.Faith - 1];
			HolyBooks.push_back(S.Faith);
			Writing Book;
			Book.Year = Eco->Years(), Book.Author = S.Ruler ? PersonName(S.RulerName) : Name, Book.Place = Name, Book.Kind = "scripture";
			Book.Text = "The book of " + SayWord(B.Word) + ": " + BeliefGloss(B.Subject, B.Claim, B.Practice) + ".";
			Library.push_back(Book);
			if (HolyBooks.size() == 1 || S.Tier >= Kingdom)
				AddEvent(Name + " writes down the holy book of " + SayWord(B.Word) + (HolyBooks.size() == 1 ? ", the first scripture in the world" : ""));
		}
		if (!Has(S.Known, Printing)) return;
		float Target = 0.4f * S.Literacy + (S.Universities ? 0.2f : 0.0f) + 0.02f * std::min<int>(S.Discoveries, 10);
		if (S.Gov == Republic || S.Gov == Democracy) Target += 0.1f;
		if (S.Ideology == Socialism) Target += 0.2f;
		S.Secular += 0.05f * (std::min(Target, 0.9f) - S.Secular);
		if (S.Secular > 0.05f)
			for (Camp& C : Camps)
				if (C.State == S.Id && !C.Faith.empty() && Dice.Chance(0.02 * S.Secular)) C.Faith.pop_back();
		if (S.Faith && S.Secular > 0.5f && Dice.Chance(0.05))
		{
			S.Faith = 0;
			if (!AnySecular || S.Tier >= Kingdom) AddEvent(Name + " parts faith from the state" + (AnySecular ? "" : ": the first state with no religion of its own"));
			AnySecular = true;
		}
	}

public:
	// Share of people in states whose band holds no belief at all.
	double Nonbelievers() const
	{
		long long All = 0, None = 0;
		for (const Camp& C : Camps)
			if (C.State) All += static_cast<long long>(C.Members.size()), None += C.Faith.empty() ? static_cast<long long>(C.Members.size()) : 0;
		return All ? static_cast<double>(None) / static_cast<double>(All) : 0.0;
	}
	int HolyBookCount() const { return static_cast<int>(HolyBooks.size()); }
	int HolyWarsSoFar() const { return HolyWars; }
	int ConversionsSoFar() const { return Conversions; }
	int ReformationsSoFar() const { return Reformations; }
	int PersecutedSoFar() const { return Persecuted; }
	// Share of the people in states who farm or herd, weighted by each state's people.
	float WorldFarmShare() const
	{
		double Farm = 0.0, All = 0.0;
		for (const Polity& S : States) Farm += S.FarmShare * S.Members, All += S.Members;
		return All > 0.0 ? static_cast<float>(Farm / All) : 0.0f;
	}
	// Last year's deaths by cause: 0 illness or old age, 1 predators, 2 hunger, 3 thirst, 4 injury (war, crime, disaster).
	// Last year's deaths between two ages (whole 5-year bands, From and To multiples of 5; To 0 means no upper limit).
	int DeathsAged(int From, int To) const
	{
		double N = 0.0;
		for (int b = From / 5; b < (To > 0 ? To / 5 : 20); ++b) N += DeadLastYear[static_cast<size_t>(b)];
		return static_cast<int>(N);
	}
	// Mean best water near camp for last year's deaths of thirst (-1 if none): tells a dry camp from a planning failure.
	// Mean over last year's hunger deaths of: 0 |latitude|, 1 camp forage kg per head, 2 stored kg per head,
	// 3 share in a state, 4 share under 5, 5 band size; -1 if nobody starved.
	double HungerDeath(int What) const { return CauseLastYear[2] ? HungerLastYear[static_cast<size_t>(std::clamp(What, 0, 5))] / CauseLastYear[2] : -1.0; }
	double ThirstDeathWater() const { return CauseLastYear[3] ? ThirstWaterLastYear / CauseLastYear[3] : -1.0; }
	int DeathsOf(int Cause) const { return CauseLastYear[static_cast<size_t>(std::clamp(Cause, 0, 4))]; }
	int CompulsoryStates() const { int N = 0; for (const Polity& S : States) N += S.Compulsory; return N; }
	int TolerantStates() const { int N = 0; for (const Polity& S : States) N += S.Tolerant; return N; }
	int SecularStates() const { return static_cast<int>(std::count_if(States.begin(), States.end(), [](const Polity& S) { return S.Secular > 0.5f && !S.Faith; })); }

private:

	// Trading partners with food to spare send some to a state in famine: a twentieth of what their
	// best-fed bands hold, to its hungriest bands.
	void SendRelief(Polity& S, std::vector<Camp*>& Mine)
	{
		std::sort(Mine.begin(), Mine.end(), [](const Camp* A, const Camp* B) { return A->Store / (A->Members.size() + 1.0f) < B->Store / (B->Members.size() + 1.0f); });
		for (uint32_t P : S.Partners)
		{
			const Polity* T = StateById(P);
			if (!T || T->Enemy == S.Id || T->Price > 1.0f) continue;
			float Sent = 0.0f;
			for (Camp& C : Camps)
				if (C.State == P && C.Store > 20.0f * static_cast<float>(C.Members.size())) Sent += 0.05f * C.Store, C.Store *= 0.95f;
			if (Sent <= 0.0f) continue;
			for (size_t k = 0; k < std::min<size_t>(3, Mine.size()); ++k) Mine[k]->Store += Sent / static_cast<float>(std::min<size_t>(3, Mine.size()));
			ReliefKg += Sent;
			if (!AnyRelief) AnyRelief = true, AddEvent(StateName(*T) + " sends food to the famine in " + StateName(S) + ", the first help of its kind");
		}
	}

	// Once a year: food prices from stores and coins; states with money mint coins (more in war,
	// which drives prices up), borrow for wars once they can bank, and default when debts grow too
	// big. Conquering farm states take slaves until ideas of rights abolish it. When food is dear the
	// treasury feeds the hungriest bands.
	// How news travels in a state: 0 word of mouth, 1 heralds and letters, 2 newspapers, 3 the telegraph,
	// 4 radio, 5 the internet.
	static int Medium(const Polity& S)
	{
		static const int Writing = SkillNamed("writing"), Printing = SkillNamed("printing"), Telegraph = SkillNamed("telegraph"), Radio = SkillNamed("radio"),
			Internet = SkillNamed("the internet");
		return Has(S.Known, Internet) ? 5 : Has(S.Known, Radio) ? 4 : Has(S.Known, Telegraph) ? 3 : Has(S.Known, Printing) ? 2 : Has(S.Known, Writing) ? 1 : 0;
	}
	static bool FreePress(const Polity& S) { return S.Gov == Democracy || S.Gov == Republic; }
	static const char* MediumName(int M)
	{
		static const char* Names[] = {"word of mouth", "heralds and letters", "newspapers", "the telegraph", "radio", "the internet"};
		return Names[std::clamp(M, 0, 5)];
	}
	// Once a year: a frightening story goes round a state, the faster the faster news travels. Where
	// many read and the press is free it is often caught as false; otherwise it takes hold, and a
	// panic drives food prices up. The story is what minds in that state hear about this year.
	void News(Polity& S)
	{
		Heard.erase(S.Id);
		const int M = Medium(S);
		static const char* Firsts[] = {"", "", "The first newspaper is printed in ", "News first travels by telegraph in ", "News is first heard on the radio in ", "News first spreads on the internet in "};
		if (M >= 2 && !(MediaSeen & (1 << (M - 2))))
			MediaSeen |= static_cast<uint8_t>(1 << (M - 2)), AddEvent(std::string(Firsts[M]) + StateName(S));
		int Sick = 0, OtherFaith = 0;
		for (const Camp& C : Camps)
			if (C.State == S.Id) Sick += C.Sick != 0, OtherFaith += S.Faith && !Shares(C, S.Faith);
		std::string Story;
		const Polity* Foe = StateById(S.Enemy);
		if (Foe) Story = "that the soldiers of " + StateName(*Foe) + " are poisoning the wells";
		else if (Sick && OtherFaith) Story = "that the sickness was brought by those who worship other gods";
		else if (Sick) Story = "that the sickness was sent by strangers from far away";
		else if (S.Price > 2.0f) Story = "that the merchants are hiding grain to starve the poor";
		else if (M >= 2 && Dice.Chance(0.1)) Story = "that the end of the world is coming within the year";
		if (Story.empty() || !Dice.Chance(0.05 + 0.05 * M)) return;
		const double Caught = S.Literacy * (FreePress(S) ? 0.8 : S.Gov == Dictatorship ? 0.1 : 0.4);
		if (Dice.Chance(Caught))
		{
			++Debunked;
			Heard[S.Id] = "a rumour " + Story + ", but the " + (M >= 2 ? std::string("newspapers") : std::string("learned")) + " say it is false";
			return;
		}
		++Rumours;
		S.Price *= 1.2f; // People hoard food.
		Heard[S.Id] = "people everywhere are saying " + Story;
		if (!(MediaSeen & 16) || (S.Tier >= Empire && M >= 2))
			AddEvent("A rumour spreads through " + StateName(S) + " by " + MediumName(M) + ": " + Story + (MediaSeen & 16 ? "" : " (the first rumour to cause a panic)"));
		MediaSeen |= 16;
	}
	void Economy(Polity& S)
	{
		static const int Money = SkillNamed("money"), Maths = SkillNamed("mathematics"), Farming = SkillNamed("farming");
		double Food = 0.0;
		std::vector<Camp*> Mine;
		for (Camp& C : Camps)
			if (C.State == S.Id) Food += C.Store, Mine.push_back(&C);
		if (Mine.empty()) return;
		const double PerHead = Food / std::max(1, S.Members);
		const bool Coined = Has(S.Known, Money), Banks = Coined && Has(S.Known, Maths) && S.City;
		if (Coined) S.Coins += (S.Enemy ? 0.1 : 0.02) * S.Treasury * 0.01; // Rulers pay soldiers by minting.
		const double MoneyLevel = 1.0 + S.Coins / (std::max(1, S.Members) * 50.0);
		S.Price = static_cast<float>(std::clamp(30.0 / (PerHead + 5.0) * MoneyLevel, 0.05, 1000.0));
		const std::string Name = StateName(S);
		// Famine: food itself is short (prices without the money's own fall in worth).
		if (S.Price / MoneyLevel > 3.0 && S.LastPrice / MoneyLevel <= 3.0)
		{
			++S.Famines, ++FaminesAll;
			if (S.Tier >= Kingdom) AddEvent("Famine in " + Name + ": food costs " + std::to_string(static_cast<int>(S.Price)) + " times what it does in good years");
		}
		if (S.Price / MoneyLevel > 3.0) SendRelief(S, Mine);
		// The green revolution: new seeds, fertilizers and watering feed far more from the same fields.
		static const int Fertilizers = SkillNamed("fertilizers"), Genetics = SkillNamed("genetics"), Irrigation = SkillNamed("irrigation");
		if (!AnyGreen && Has(S.Known, Fertilizers) && Has(S.Known, Genetics) && Has(S.Known, Irrigation))
			AnyGreen = true, AddEvent("The green revolution begins in " + Name + ": new seeds, fertilizers and watering feed far more from the same fields");
		// Relief from the treasury when food is dear.
		if (S.Price > 2.0f && S.Treasury > 0.0f)
		{
			std::sort(Mine.begin(), Mine.end(), [](const Camp* A, const Camp* B) { return A->Store / (A->Members.size() + 1.0f) < B->Store / (B->Members.size() + 1.0f); });
			for (size_t k = 0; k < std::min<size_t>(3, Mine.size()) && S.Treasury > 0.0f; ++k)
			{
				const float Give = std::min(S.Treasury, 2.0f * static_cast<float>(Mine[k]->Members.size()));
				Mine[k]->Store += Give, S.Treasury -= Give;
			}
		}
		Markets(S, Name, Banks, MoneyLevel);
		S.LastPrice = S.Price;
		// Debts: wars are paid for on credit, repaid from the treasury.
		if (Banks && S.Enemy) S.Debt += S.Members * 0.5;
		const float Repay = static_cast<float>(std::min<double>(S.Debt, 0.05 * S.Treasury));
		S.Debt -= Repay, S.Treasury -= Repay;
		if (S.Debt > 20.0 * std::max(1, S.Members))
		{
			std::string T = Name + " cannot pay its debts and defaults";
			T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
			if (S.Tier >= Kingdom) AddEvent(T);
			S.Debt = 0.0, S.Wealth *= 0.5, S.Partners.clear();
		}
		// Slavery and its end.
		if (!S.Slavery && !S.Abolished && S.Conquests > 0 && Has(S.Known, Farming) && S.Ideology != Liberalism && Dice.Chance(0.05))
		{
			S.Slavery = true;
			if (!AnySlavery || S.Tier >= Empire) AddEvent(Name + " puts the people it conquered to forced work: slavery");
			AnySlavery = true;
		}
		if (S.Slavery && (S.Ideology == Liberalism || S.Gov == Democracy || S.Revolutions > 0) && S.Literacy > 0.3f && Dice.Chance(0.05))
		{
			S.Slavery = false, S.Abolished = true;
			std::string T = Name + " abolishes slavery" + (AnyAbolition ? "" : ", the first state to do so");
			T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
			AddEvent(T);
			AnyAbolition = true;
		}
	}

	// Inflation from minting, runaway prices, and a share market that booms and crashes.
	void Markets(Polity& S, const std::string& Name, bool Banks, double MoneyLevel)
	{
		static const int Printing = SkillNamed("printing"), Computers = SkillNamed("computers");
		const float Before = S.MoneyWorth;
		S.MoneyWorth = static_cast<float>(1.0 / MoneyLevel);
		S.Inflation = Before > 0.0f ? std::max(0.0f, Before / S.MoneyWorth - 1.0f) : 0.0f;
		if (S.Inflation > 1.0f && S.Tier >= Kingdom)
		{
			++Hyperinflations;
			AddEvent("Prices in " + Name + " more than double in a year: its money is printed faster than goods are made");
			S.Coins *= 0.1; // A new money replaces the old.
		}
		if (S.Market <= 0.0f)
		{
			if (!Banks || !Has(S.Known, Printing) || S.Literacy < 0.1f) return;
			S.Market = 1.0f;
			if (!AnyExchange || S.Tier >= Empire) AddEvent(Name + " opens a share market where traders buy parts of companies" + (AnyExchange ? "" : ", the first stock exchange"));
			AnyExchange = true;
			return;
		}
		// Shares grow with trade and peace and swing on rumor; the higher they float above the real economy, the likelier a crash.
		const float Trend = 0.02f + 0.01f * std::min<size_t>(S.Partners.size(), 3) - (S.Enemy ? 0.03f : 0.0f);
		const float Swing = Has(S.Known, Computers) ? 0.2f : 0.1f;
		S.Market *= 1.0f + Trend + Swing * static_cast<float>(Dice.Uniform() - 0.5);
		if (Dice.Chance(0.03)) Crash(S, true); // About one crash a generation, as in real markets.
	}

	void Crash(Polity& S, bool Spread)
	{
		static const int Univ = SkillNamed("universities");
		// A central bank (banks plus economists from the universities) softens the fall.
		S.Market *= S.Universities > 0 && Has(S.Known, Univ) ? 0.7f : 0.5f;
		S.Wealth *= 0.85, ++S.Crashes, ++CrashesAll;
		if (S.Tier >= Empire || CrashesAll == 1) AddEvent("The share market of " + StateName(S) + " crashes; banks fail and many lose their work" + (CrashesAll == 1 ? ", the first crash" : ""));
		if (!Spread) return;
		for (uint32_t P : S.Partners) // Panic spreads along trade.
			if (Polity* O = StateById(P); O && O->Market > 0.0f && Dice.Chance(0.4)) Crash(*O, false);
	}

	// The people rise and overthrow their rulers; the state becomes a republic, or a dictatorship of
	// the revolutionaries, and the rich bands' stores are shared out.
	void Revolt(Polity& S, const Camp& Seat, const Npc* Leader)
	{
		if (!Leader)
			for (int i : Seat.Members)
			{
				const Npc& P = Npcs[static_cast<size_t>(i)];
				if (P.Id != S.Ruler && P.AgeYears() >= 18.0 && P.AgeYears() < 45.0 && (!Leader || P.Reputation > Leader->Reputation)) Leader = &P;
			}
		const std::string Old = StateName(S);
		S.Gov = S.Ideology == Socialism ? Dictatorship : Republic;
		S.Revolutions += 1;
		if (Leader) S.Ruler = Leader->Id, S.RulerName = Leader->Name, S.Rulers += 1, Remember(*Leader, "led the revolution in " + Old);
		double Total = 0.0;
		int N = 0;
		for (Camp& C : Camps)
			if (C.State == S.Id) Total += C.Store, ++N;
		for (Camp& C : Camps)
			if (C.State == S.Id) C.Store = static_cast<float>(0.5 * C.Store + 0.5 * Total / std::max(1, N));
		std::string T = "Revolution in " + Old + (Leader ? ", led by " + PersonName(Leader->Name) : std::string()) + ": the rulers are overthrown and it becomes a " + GovName(S.Gov);
		if (!AnyRevolution || S.Tier >= Kingdom) AddEvent(T);
		AnyRevolution = true;
	}

	// The books a state's people can read: its own libraries', and with printing, those of the states it trades with.
	SkillSet PrintedFor(const Polity& S) const
	{
		static const int Printing = SkillNamed("printing");
		SkillSet Books = S.Written | (S.Libraries ? Ruins : SkillSet(0)); // A library gathers the books of fallen states too.
		if (Has(S.Known, Printing))
			for (uint32_t P : S.Partners)
				if (const Polity* T = StateById(P)) Books |= T->Written;
		return Books;
	}

	// Once a year: states that read the sky keep a calendar, their faith gets a great festival, and
	// a rich treasury raises temples and monuments in the capital.
	void Culture(Polity& S)
	{
		static const int Astronomy = SkillNamed("astronomy"), Writing = SkillNamed("writing");
		const std::string Name = StateName(S);
		if (!S.Calendar && Has(S.Known, Astronomy) && Has(S.Known, Writing))
		{
			S.Calendar = true;
			if (!AnyCalendar) AnyCalendar = true, AddEvent("The first calendar: the sky-watchers of " + Name + " write down a year of 365 days");
		}
		if (S.Faith && !S.Festival && Dice.Chance(0.05))
		{
			const Camp* Seat = nullptr;
			if (auto It = CampSlots.find(S.Capital); It != CampSlots.end()) Seat = &Camps[static_cast<size_t>(It->second)];
			S.Festival = static_cast<uint16_t>((Seat ? Seat->Words[5] : 1u) * 131u + S.Id * 7u + 1u);
			if (!AnyFestival || S.Tier >= Kingdom)
			{
				std::string T = Name + " holds its first festival of " + PersonName(S.Festival) + " for its gods";
				T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
				AddEvent(T);
			}
			AnyFestival = true;
		}
		const float Cost = 2000.0f * static_cast<float>(S.Monuments + 1);
		if (S.City && S.Treasury > Cost && Dice.Chance(0.1))
		{
			S.Treasury -= Cost;
			++S.Monuments;
			static const char* Kinds[] = {"a great temple", "a tomb for its rulers", "a tall monument", "a palace", "great walls"};
			const int Which = static_cast<int>((S.Id + S.Monuments) % 5);
			const std::string What = Kinds[Which];
			if (S.Tier >= Kingdom)
			{
				if (Which == 0 && S.Faith && S.Faith <= BeliefLog.size()) LeaveRelic(S, 7, 3, 0, GodsFact(S.Faith));
				else if (Which == 1) LeaveRelic(S, 2, 1, S.Dead, CustomText(1, S.Dead));
				else if (Which == 4) LeaveRelic(S, 5, 2, S.Strangers, CustomText(2, S.Strangers));
				else LeaveRelic(S, 1, 0, S.RuleBy, CustomText(0, S.RuleBy));
			}
			if (!AnyMonument || S.Tier >= Kingdom)
			{
				std::string T = Name + " raises " + What + " in the city of " + PersonName(S.City) + (AnyMonument ? "" : ", the first great building in the world");
				T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
				AddEvent(T);
			}
			AnyMonument = true;
		}
	}

	// How much likelier than others someone in a camp is to find new things: those who can read,
	// and above all those near libraries and universities. Shares out the world's finds; the pace
	// stays history's.
	double Scholarship(const Camp& C) const
	{
		const Polity* S = C.State ? StateById(C.State) : nullptr;
		return S ? 1.0 + 2.0 * S->Literacy + (S->Libraries ? 0.5 : 0.0) + (S->Universities ? 2.0 : 0.0) : 1.0;
	}

	// Once a year: fields farmed year after year wear out (faster where they are watered, as salt
	// builds up; slower with herds' dung and far slower with fertilizers), and rest back when left.
	// Farming forest clears it. A state whose fields are worn out may collapse.
	void WearLand()
	{
		static const int Farming = SkillNamed("farming"), Irrigation = SkillNamed("irrigation"), Herding = SkillNamed("herding"), Fertilizers = SkillNamed("fertilizers");
		std::unordered_set<int64_t> Farmed;
		std::unordered_map<uint32_t, std::pair<double, int>> StateWear;
		for (const Camp& C : Camps)
		{
			if (!Has(C.Known, Farming) || C.Members.empty()) continue;
			const int64_t Key = KeyOf(C.Lat, C.Lon);
			if (!Farmed.insert(Key).second) continue;
			auto [It, New] = Worn.emplace(Key, 0.0);
			if (New && Eco->PlantCover(C.Lat, C.Lon) > 0.6 && Dice.Chance(HuntShare(C))) ForestCleared += 1; // Parks spare some forest.
			const double Wear = 0.0005 * (Has(C.Known, Irrigation) ? 2.0 : 1.0) * (Has(C.Known, Herding) ? 0.6 : 1.0) * (Has(C.Known, Fertilizers) ? 0.2 : 1.0);
			It->second = std::min(0.5, It->second + Wear);
			if (C.State) StateWear[C.State].first += It->second, StateWear[C.State].second += 1;
		}
		for (auto It = Worn.begin(); It != Worn.end();)
		{
			if (!Farmed.count(It->first)) It->second -= 0.02;
			It = It->second <= 0.0 ? Worn.erase(It) : std::next(It);
		}
		for (Polity& S : States)
		{
			auto W = StateWear.find(S.Id);
			if (W == StateWear.end() || W->second.first / W->second.second < 0.35 || !Dice.Chance(0.05)) continue;
			for (Camp& C : Camps)
				if (C.State == S.Id) C.State = 0;
			S.Conquests = -1; // Not a plain fall: told here.
			std::string T = StateName(S) + " collapses: its worn-out fields can no longer feed its people";
			T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
			if (S.Tier >= Kingdom || !AnyCollapse) AddEvent(T);
			AnyCollapse = true;
		}
	}

	// Tonnes of CO2 a year each person in a state burns, from steam to engines and power stations;
	// clean power cuts it.
	static double FuelPerHead(SkillSet Known)
	{
		static const std::pair<int, double> Burners[] = {{SkillNamed("steam engines"), 0.5}, {SkillNamed("factories"), 1.0}, {SkillNamed("railways"), 0.5},
			{SkillNamed("engines"), 1.5}, {SkillNamed("electricity"), 1.5}, {SkillNamed("flight"), 0.5}, {SkillNamed("computers"), 0.5}};
		static const std::pair<int, double> Clean[] = {{SkillNamed("solar power"), 0.6}, {SkillNamed("nuclear power"), 0.8}, {SkillNamed("fusion power"), 0.1}};
		static const int Mills = SkillNamed("water mills"), Power = SkillNamed("electricity");
		double T = 0.0;
		for (const auto& [K, More] : Burners) T += Has(Known, K) ? More : 0.0;
		for (const auto& [K, Times] : Clean) T *= Has(Known, K) ? Times : 1.0;
		if (Has(Known, Mills) && Has(Known, Power)) T *= 0.85; // Dams turn rivers into power.
		return T;
	}

	// Once the world has warmed a degree and the league of nations meets, its members agree to burn
	// less; states join year by year, first those whose people care for the land or choose their rulers.
	void ClimateTreaty()
	{
		if (TreatyYear <= 0.0)
		{
			if (Eco->Greenhouse() < 1.0 || LeagueYear <= 0.0) return;
			TreatyYear = Eco->Years();
			AddEvent("The world's states agree a treaty to burn less coal, oil and gas, after the world has warmed a degree");
		}
		for (Polity& S : States)
			if (!S.Treaty && InLeague(S) && FuelPerHead(S.Known) > 0.0 && Dice.Chance(S.Ideology == Environmentalism ? 0.3 : S.Gov == Democracy ? 0.1 : 0.03))
			{
				S.Treaty = true;
				if (S.Tier >= Empire) AddEvent(StateName(S) + " signs the climate treaty");
			}
	}

	// Once a year: industry burns coal, oil and gas, warming the world, until the fuel runs low.
	void BurnFuel()
	{
		double Tonnes = 0.0;
		ClimateTreaty();
		for (const Polity& S : States) Tonnes += S.RealPeople * StateFuelPerHead(S); // Real-scale people, so a world of factories burns what ours does.
		const double Left = std::max(0.0, 1.0 - Eco->FuelBurnedGt() / 18000.0); // About 18,000 Gt of CO2 in all the coal, oil and gas there is.
		const double Gt = Tonnes / 1e9 * std::min(1.0, 4.0 * Left);
		FuelThisYear = Gt;
		if (Gt <= 0.0) return;
		Eco->Burn(Gt);
		char Buf[160];
		while (Eco->Greenhouse() >= NextWarmMark)
		{
			std::snprintf(Buf, sizeof(Buf), "Burning fuel has warmed the world by %d degrees: the air holds %.0f ppm of CO2", NextWarmMark, Eco->Co2Ppm());
			AddEvent(Buf);
			++NextWarmMark;
		}
		if (Left < 0.25 && !FuelRunningOut) FuelRunningOut = true, AddEvent("The world's coal, oil and gas are running out");
	}

	// How deadly the weapons in a set of skills are: 1 for spears, more for bronze, iron, guns, engines and planes.
	static double WeaponsOf(SkillSet Known)
	{
		static const std::pair<int, double> Arms[] = {{SkillNamed("bows and arrows"), 0.3}, {SkillNamed("bronze"), 0.3}, {SkillNamed("iron"), 0.4},
			{SkillNamed("gunpowder"), 1.0}, {SkillNamed("engines"), 1.5}, {SkillNamed("flight"), 1.5}, {SkillNamed("rockets"), 1.0}};
		double W = 1.0;
		for (const auto& [K, More] : Arms) W += Has(Known, K) ? More : 0.0;
		return W;
	}

	// Keeps a year's fighting, and tells the history of sieges and the deadliest battles.
	void NoteBattle(const Battle& B, bool Big)
	{
		Battles.push_back(B);
		if (Battles.size() > 2000) Battles.erase(Battles.begin(), Battles.begin() + 1000);
		const int Dead = B.WinnerDead + B.LoserDead;
		std::string Where = (B.Siege ? "The siege of " : "The battle of ") + PersonName(B.Place);
		if (Dead > DeadliestBattle && Dead >= 20)
		{
			DeadliestBattle = Dead;
			AddEvent(Where + ", the deadliest yet: " + B.Winner + " defeats " + B.Loser + "; " + std::to_string(Dead) + " killed" +
				(B.Refugees ? ", " + std::to_string(B.Refugees) + " flee" : std::string()));
		}
		else if (Big && B.Siege)
			AddEvent(Where + ": " + B.Winner + " besieges " + B.Loser + "'s capital; " + std::to_string(Dead) + " killed");
	}

	// How much fighting a state can field: its people, armed with what any of them knows how to make.
	double StrengthOf(const Polity& S) const
	{
		static const std::vector<int> Arms = []
		{
			std::vector<int> A;
			for (const char* N : {"bows and arrows", "bronze", "the wheel", "iron", "sailing ships", "gunpowder", "engines", "flight", "rockets", "computers"})
				A.push_back(SkillNamed(N));
			return A;
		}();
		double Armed = 1.0;
		for (int K : Arms) Armed += Has(S.Known, K) ? 0.4 : 0.0;
		double Friends = 0.0;
		for (uint32_t A : S.Allies)
			if (const Polity* F = StateById(A)) Friends += 0.5 * F->Members;
		return (S.Members + Friends) * Armed * (S.City ? 1.2 : 1.0);
	}

	void NoteState(const Polity& S, const std::string& Text, bool Always = false)
	{
		const int Bit = 1 << S.Tier;
		if (!(TiersSeen & Bit))
		{
			TiersSeen = static_cast<uint8_t>(TiersSeen | Bit);
			std::string T = StateName(S);
			AddEvent("The first " + std::string(TierName(S.Tier)) + " in the world: " + T + ", with " + std::to_string(S.Bands) + " bands and " +
				std::to_string(S.Members) + " people" + (S.Ruler ? ", ruled by " + PersonName(S.RulerName) : std::string()));
			if (const Npc* R = Find(S.Ruler)) Remember(*R, "ruled " + T + ", the first " + TierName(S.Tier) + " in the world");
			return;
		}
		if (Always || S.Tier >= Kingdom) AddEvent(Text);
	}

	Polity& FoundState(int Slot, const Npc* Ruler, uint8_t Tier)
	{
		Camp& C = Camps[static_cast<size_t>(Slot)];
		Polity S;
		S.Id = NextStateId++;
		S.Word = static_cast<uint16_t>(C.Words[3] * 131u + C.Words[5] * 17u + S.Id * 7919u);
		S.Tier = Tier;
		S.Rule = Dice.Chance(0.6) ? 0 : 1;
		S.Capital = C.Id;
		S.Founded = Eco->Years();
		S.Lat = C.Lat, S.Lon = C.Lon;
		if (Ruler) S.Ruler = Ruler->Id, S.RulerName = Ruler->Name, S.Founder = Ruler->Id;
		S.Faith = C.Faith.empty() ? 0 : C.Faith.front();
		S.Bands = 1;
		S.Members = static_cast<int>(C.Members.size());
		S.Known = C.Known;
		C.State = S.Id;
		++StatesFounded;
		States.push_back(S);
		return States.back();
	}

	// The camps of each state, as slots, and its size and knowledge, from scratch.
	std::unordered_map<uint32_t, std::vector<int>> TallyStates()
	{
		std::unordered_map<uint32_t, std::vector<int>> Of;
		for (Polity& S : States) S.Bands = S.Members = 0, S.Known = 0;
		std::unordered_map<uint32_t, double> SchoolsMoved, PerHeadNow; // A band that changes state takes its share of schools with it.
		std::unordered_map<uint32_t, std::pair<float, float>> Rich; // Least and most food put by per head.
		for (size_t c = 0; c < Camps.size(); ++c)
		{
			Camp& C = Camps[c];
			if (!C.State) continue;
			Polity* S = StateById(C.State);
			if (!S)
			{
				C.State = 0;
				continue;
			}
			if (C.Members.empty()) continue;
			if (C.TalliedState != C.State && C.TalliedState != UINT32_MAX)
			{
				auto From = SchoolsPerHead.find(C.TalliedState);
				const double Took = From == SchoolsPerHead.end() ? 0.0 : From->second * static_cast<double>(C.Members.size());
				SchoolsMoved[C.TalliedState] -= Took, SchoolsMoved[C.State] += Took;
				if (const Polity* Old = StateById(C.TalliedState)) S->Written |= Old->Written; // A band that changes rulers keeps its books.
			}
			C.TalliedState = C.State;
			S->Bands += 1;
			S->Members += static_cast<int>(C.Members.size());
			S->Known |= C.Known;
			Of[S->Id].push_back(static_cast<int>(c));
			const float PerHead = C.Store / static_cast<float>(C.Members.size());
			auto R = Rich.emplace(S->Id, std::make_pair(PerHead, PerHead));
			R.first->second.first = std::min(R.first->second.first, PerHead), R.first->second.second = std::max(R.first->second.second, PerHead);
		}
		for (Polity& S : States)
		{
			auto R = Rich.find(S.Id);
			S.Inequality = R == Rich.end() ? 1.0f : (R->second.second + 1.0f) / (R->second.first + 1.0f);
			S.Fertility = 1.0f; // Set with the cities below.
			auto Moved = SchoolsMoved.find(S.Id);
			if (Moved != SchoolsMoved.end()) S.Schools = static_cast<uint16_t>(std::lround(std::clamp(static_cast<double>(S.Schools) + Moved->second, 0.0, 65535.0)));
			PerHeadNow[S.Id] = static_cast<double>(S.Schools) / std::max(1, S.Members);
			S.Literacy = std::min(S.Rights >= 2 ? 0.95f : 0.55f, static_cast<float>(S.Schools) * 10.0f / static_cast<float>(std::max(1, S.Members))); // Until girls go to school, most women can't read.
			// Knowing of a thing is not being able to build it: factories need cities and readers,
			// and the newest things universities and a mostly reading people as well.
			const bool Industry = S.City && S.Literacy >= 0.15f;
			if (!Industry) S.Known &= ~IndustrialSkills();
			else if (S.Literacy < 0.4f || !S.Universities) S.Known &= ~ModernSkills();
			// Its cities: the share of its people who live in towns grows with what feeds and moves them.
			S.RealPeople = S.Members * RealPerPerson(S.Known, S.LifeExpectancy);
			Farms(S);
			S.CityPeople = S.CapitalPeople = S.Towns = 0;
			if (!S.City) continue;
			static const std::pair<int, double> Urbanizing[] = {{SkillNamed("cities"), 0.05}, {SkillNamed("money"), 0.02}, {SkillNamed("roads"), 0.02},
				{SkillNamed("irrigation"), 0.01}, {SkillNamed("printing"), 0.02}, {SkillNamed("factories"), 0.08}, {SkillNamed("railways"), 0.07},
				{SkillNamed("electricity"), 0.08}, {SkillNamed("fertilizers"), 0.06}, {SkillNamed("engines"), 0.05}, {SkillNamed("computers"), 0.05},
				{SkillNamed("the internet"), 0.03}};
			double Share = 0.03;
			for (const auto& [Skill, More] : Urbanizing)
				if (Has(S.Known, Skill)) Share += More;
			S.Towns = std::max(1, S.Bands / 6);
			S.CityPeople = static_cast<int>(S.Members * Share);
			S.CapitalPeople = S.Towns == 1 ? S.CityPeople : static_cast<int>(S.CityPeople * 0.3);
			// The demographic transition: where most read and many live in towns, families get smaller.
			S.Fertility = static_cast<float>((1.0 - 0.65 * S.Literacy * std::min(1.0, 2.0 * Share)) * (S.Rights >= 2 ? 0.85 : 1.0)); // Schooled women marry later.
		}
		SchoolsPerHead.swap(PerHeadNow);
		return Of;
	}

	// How farming changed: each new tool frees farm hands for other work (about nine in ten farmed
	// before iron ploughs, a few in a hundred with tractors, fertilizers and machines).
	void Farms(Polity& S)
	{
		static const int Farming = SkillNamed("farming"), Herding = SkillNamed("herding");
		struct Step { int Skill; float Keep; const char* First; };
		static const Step Steps[] = {
			{SkillNamed("iron"), 0.9f, "Iron ploughs turn heavier soils in "},
			{SkillNamed("water mills"), 0.9f, "Mills grind the grain and fields are rotated with beans and fallow in "},
			{SkillNamed("steam engines"), 0.7f, "Farms in %s are fenced and run for the market, and farm hands leave for the towns"},
			{SkillNamed("engines"), 0.5f, "The first tractors plough the fields of "},
			{SkillNamed("fertilizers"), 0.4f, "Made fertilizers double the harvests of "},
			{SkillNamed("robots"), 0.5f, "Machines that steer themselves sow and reap in "}};
		if (!Has(S.Known, Farming) && !Has(S.Known, Herding)) { S.FarmShare = 0.0f; return; }
		float Share = 0.9f;
		for (size_t i = 0; i < std::size(Steps); ++i)
		{
			if (!Has(S.Known, Steps[i].Skill) || !Has(S.Known, Farming)) continue;
			Share *= Steps[i].Keep;
			if (!(FarmSeen & (1 << i)))
			{
				FarmSeen |= 1 << i;
				std::string T = Steps[i].First;
				const size_t At = T.find("%s");
				if (At != std::string::npos) T.replace(At, 2, StateName(S));
				else T += StateName(S);
				T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
				AddEvent(T);
			}
		}
		S.FarmShare = Share;
	}

	// A band, and those near it that follow it, break away from their state into one of their own.
	void BreakAway(int Slot, const Npc* Leader, const std::string& Why)
	{
		Camp& C = Camps[static_cast<size_t>(Slot)];
		Polity* Old = StateById(C.State);
		if (!Old) return;
		const std::string OldName = StateName(*Old);
		const uint32_t OldId = Old->Id;
		const uint8_t Tier = static_cast<uint8_t>(Old->Tier >= Empire ? Kingdom : Chiefdom);
		const bool Loud = Old->Tier >= Kingdom;
		const double Lat = C.Lat, Lon = C.Lon;
		const uint32_t NewId = FoundState(Slot, Leader, Tier).Id;
		for (int N : CampSlotsNear(Lat, Lon, 80.0))
			if (Camps[static_cast<size_t>(N)].State == OldId && Camps[static_cast<size_t>(N)].Id != StateById(OldId)->Capital && Dice.Chance(0.5))
				Camps[static_cast<size_t>(N)].State = NewId;
		StateById(OldId)->LastLoss = 2;
		Polity& New = *StateById(NewId);
		const Polity& From = *StateById(OldId);
		New.Rights = From.Rights, New.Compulsory = From.Compulsory; // Its people keep the rights and schooling they had,
		if (From.Gov != Chieftain && From.Gov != Dictatorship) New.Gov = From.Gov; // and the kind of rule they knew.
		New.Justice = From.Justice;
		if (Loud || Leader)
		{
			const std::string Text = (Leader ? PersonName(Leader->Name) + " " + Why : Why) + ": " + StateName(New) + " breaks away from " + OldName;
			NoteState(New, Text, Loud);
			if (Leader) Remember(*Leader, Why + " and founded " + StateName(New) + ", breaking away from " + OldName);
		}
	}

	// Once a year: states gather tribute, crown rulers, grow, go to war, break up and fall, and new
	// ones rise where bands that farm or live in villages draw together.
	void Govern(int Days)
	{
		StateDays += Days;
		if (StateDays < 365) return;
		StateDays -= 365;
		Census();
		Disasters();
		static const int Villages = SkillNamed("villages"), Farming = SkillNamed("farming"), Writing = SkillNamed("writing"),
			Cities = SkillNamed("cities"), LawSkill = SkillNamed("laws"), Money = SkillNamed("money"),
			Printing = SkillNamed("printing");
		auto Of = TallyStates();
		const double Year = Eco->Years();
		for (size_t s = 0; s < States.size(); ++s)
		{
			Polity& S = States[s];
			std::vector<int>& Mine = Of[S.Id];
			if (Mine.empty()) continue;
			// The capital: the ruler's camp, or the biggest left if it has gone.
			int Capital = -1;
			auto It = CampSlots.find(S.Capital);
			if (It != CampSlots.end() && Camps[static_cast<size_t>(It->second)].State == S.Id && !Camps[static_cast<size_t>(It->second)].Members.empty())
				Capital = It->second;
			if (Capital < 0)
			{
				Capital = Mine.front();
				for (int c : Mine)
					if (Camps[static_cast<size_t>(c)].Members.size() > Camps[static_cast<size_t>(Capital)].Members.size()) Capital = c;
				S.Capital = Camps[static_cast<size_t>(Capital)].Id;
				S.City = 0;
			}
			Camp& Seat = Camps[static_cast<size_t>(Capital)];
			S.Lat = Seat.Lat, S.Lon = Seat.Lon;
			// A new ruler when the old one dies or leaves.
			int Split = -1; // A band that breaks away at the end of this state's turn.
			const char* Why = "";
			const Npc* R = Find(S.Ruler);
			if (!R || Camps[static_cast<size_t>(CampSlot(R->Camp))].State != S.Id)
			{
				const Npc* Next = nullptr;
				if (S.Rule == 0 && S.Ruler)
					for (int c : Mine)
						for (int i : Camps[static_cast<size_t>(c)].Members)
						{
							const Npc& P = Npcs[static_cast<size_t>(i)];
							if ((P.Mother == S.Ruler || P.Father == S.Ruler) && P.AgeYears() >= 14.0 && (!Next || P.AgeDays > Next->AgeDays)) Next = &P;
						}
				// Without an heir, or now and then anyway, a big state fights over who rules, and splits.
				if (S.Bands >= 6 && Mine.size() >= 6 && S.Gov != Republic && S.Gov != Democracy && ((S.Rule == 0 && !Next) || Dice.Chance(0.04)))
				{
					int Far = -1;
					double FarKm = 0.0;
					for (int c : Mine)
					{
						const Camp& C = Camps[static_cast<size_t>(c)];
						const double Km = DistanceKm(C.Lat, C.Lon, Seat.Lat, Seat.Lon);
						if (c != Capital && C.Leader && Km > FarKm) Far = c, FarKm = Km;
					}
					if (Far >= 0) Split = Far, Why = S.Bands >= 20 ? "starts a civil war and claims the throne" : "claims the throne";
					if (Far >= 0 && S.Bands >= 20) S.CivilWars += 1;
				}
				if (!Next) Next = Find(Seat.Leader);
				if (!Next)
					for (int i : Seat.Members)
						if (Npcs[static_cast<size_t>(i)].AgeYears() >= 16.0 && (!Next || Npcs[static_cast<size_t>(i)].AgeDays > Next->AgeDays)) Next = &Npcs[static_cast<size_t>(i)];
				const uint32_t Old = S.Ruler;
				S.Ruler = Next ? Next->Id : 0;
				S.RulerName = Next ? Next->Name : 0;
				S.Rulers += 1;
				Succeed(S, Next, Old);
				if (Next && S.Tier >= Empire)
					AddEvent(PersonName(Next->Name) + " becomes ruler number " + std::to_string(S.Rulers) + " of " + StateName(S));
			}
			// Tribute flows to the capital; the state's gods become everyone's.
			for (int c : Mine)
			{
				Camp& C = Camps[static_cast<size_t>(c)];
				if (c == Capital) continue;
				const float Paid = TaxRate(S.Gov) * (S.Slavery ? 1.2f : 1.0f) * C.Store;
				C.Store -= Paid;
				Seat.Store += 0.8f * Paid; // Some is lost on the way.
				S.Treasury += Paid;
				if (S.Faith && !Shares(C, S.Faith) && C.Faith.size() < 3 && Dice.Chance(0.1)) C.Faith.push_back(S.Faith);
				// The capital's speech spreads through a kingdom: a word at a time, bands far off come to speak it.
				if (S.Tier >= Kingdom && C.Kind == Seat.Kind && Dice.Chance(0.2))
				{
					const int w = static_cast<int>(Dice.Next() % kWords);
					C.Words[static_cast<size_t>(w)] = Seat.Words[static_cast<size_t>(w)];
				}
			}
			if (!S.Faith && !Seat.Faith.empty()) S.Faith = Seat.Faith.front();
			if (S.Bands == 1 && S.Tier == Chiefdom && Split < 0 && Dice.Chance(0.2)) // One band alone is no chiefdom for long.
			{
				Seat.State = 0;
				continue;
			}
			Customs(S, Seat); // Before growing up, so a kingdom rises with its own customs.
			// Growing up: more bands, writing, cities, laws and money.
			const std::string Was = StateName(S);
			// A chiefdom grows into a kingdom with ten bands, or sooner as a city-state: a walled city that writes
			// rules its countryside as a kingdom does, however few bands live around it (Uruk, Athens).
			if (S.Tier == Chiefdom && (Has(S.Known, Writing) || Has(S.Known, Cities)) && (S.Bands >= 10 || (S.City && Has(S.Known, Writing) && S.Bands >= 3))) S.Tier = Kingdom;
			else if (S.Tier == Kingdom && S.Bands >= 40 && S.Conquests >= 1 && Has(S.Known, LawSkill) && Has(S.Known, Money)) S.Tier = Empire;
			else if ((S.Tier == Kingdom || S.Tier == Empire) && S.Bands >= 20 && Has(S.Known, Printing)) S.Tier = Nation;
			if (StateName(S) != Was)
			{
				std::string T = Was + " grows into " + StateName(S) + ", with " + std::to_string(S.Bands) + " bands and " + std::to_string(S.Members) + " people";
				T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
				NoteState(S, T);
				if (S.Tier == Kingdom) Rises(S);
				else AddHistory(HistoryEntry::GreatEvent, 3.0f + S.Tier, T);
			}
			if (!S.City && Has(Seat.Known, Cities))
			{
				S.City = static_cast<uint16_t>(Seat.Words[2] * 977u + S.Id * 31u + 1u);
				NoteState(S, PersonName(S.RulerName) + " makes the city of " + PersonName(S.City) + " the capital of " + StateName(S));
			}
			Institutions(S);
			NoteWater(&S);
			TakeScript(S);
			Culture(S);
			Politics(S, Seat);
			Ideas(S, Seat);
			Faiths(S);
			Arts(S, Seat);
			Crime(S);
			Family(S);
			Sports(S);
			SpaceRace(S);
			Migrate(S);
			RoyalMarriage(S);
			Nature(S);
			Economy(S);
			News(S);
			// Bands too far from the capital, or who no longer speak its tongue or share its gods, may break away.
			const double Reach = StateReachKm(S);
			const double Order = (MoralGods(S) ? 0.8 : 1.0) / (1.0 + 0.3 * static_cast<double>(S.Laws.size()) + 0.15 * OfficialsPerBand(S.Known));
			for (int c : Mine)
			{
				if (c == Capital) continue;
				Camp& C = Camps[static_cast<size_t>(c)];
				const double Km = DistanceKm(C.Lat, C.Lon, Seat.Lat, Seat.Lon);
				if (Km > Reach * 1.3 && Dice.Chance(0.2))
				{
					C.State = 0, S.LastLoss = 1;
					continue;
				}
				const double Risk = Order * (0.002 + (Understand(C, Seat) ? 0.0 : 0.01) + (S.Faith && !Shares(C, S.Faith) ? 0.01 : 0.0) + (Km > Reach ? 0.02 : 0.0));
				if (Split < 0 && C.Leader && C.Members.size() >= 15 && Dice.Chance(Risk)) Split = c, Why = "leads a revolt";
			}
			if (Split >= 0)
			{
				BreakAway(Split, Find(Camps[static_cast<size_t>(Split)].Leader), Why);
				break; // The list of states changed; the rest take their turn next year.
			}
		}

		// Wars: each year of fighting, the weaker side tends to lose its nearest bands to the stronger;
		// lose too many, or the capital, and it is conquered.
		Of = TallyStates();
		for (size_t s = 0; s < States.size(); ++s)
		{
			Polity& A = States[s];
			Polity* B = StateById(A.Enemy);
			if (!B || B->Enemy != A.Id || A.Bands == 0 || B->Bands == 0)
			{
				A.Enemy = 0, A.WarYears = 0;
				continue;
			}
			if (A.Id > B->Id) continue; // Each war is fought once a year, by the side with the lower id.
			A.WarYears += 1, B->WarYears += 1;
			const double SA = StrengthOf(A), SB = StrengthOf(*B);
			const bool AWins = Dice.Chance(SA / std::max(1.0, SA + SB));
			Polity& Win = AWins ? A : *B;
			Polity& Lose = AWins ? *B : A;
			std::vector<int>& Lost = Of[Lose.Id];
			std::sort(Lost.begin(), Lost.end(), [&](int X, int Y)
			{
				const Camp& P = Camps[static_cast<size_t>(X)];
				const Camp& Q = Camps[static_cast<size_t>(Y)];
				return DistanceKm(P.Lat, P.Lon, Win.Lat, Win.Lon) < DistanceKm(Q.Lat, Q.Lon, Win.Lat, Win.Lon);
			});
			size_t Taken = std::min(Lost.size(), static_cast<size_t>(1 + Lose.Bands / 8));
			// A walled capital city holds out for a year unless the attackers are far stronger.
			Battle Fight;
			Fight.Year = Eco->Years(), Fight.Winner = StateName(Win), Fight.Loser = StateName(Lose);
			for (size_t k = 0; k < Taken; ++k)
				if (Camps[static_cast<size_t>(Lost[k])].Id == Lose.Capital && Lose.City)
				{
					Fight.Siege = true;
					if (StrengthOf(Win) < 2.0 * StrengthOf(Lose) && Dice.Chance(0.6)) Taken = k; // The siege fails this year.
					break;
				}
			// Deadlier weapons kill more of those who fight; the winners lose fewer.
			const double Deadly = std::min(0.6, 0.06 * WeaponsOf(Win.Known | Lose.Known));
			auto Fighting = [&](Camp& C, double Rate)
			{
				int Dead = 0;
				for (int i : C.Members)
				{
					Npc& P = Npcs[static_cast<size_t>(i)];
					if (P.Health > 0.0f && P.AgeYears() >= 16.0 && P.AgeYears() < 50.0 && Dice.Chance(Rate)) P.Health = 0.0f, ++Dead;
				}
				return Dead;
			};
			const auto Front = Of[Win.Id];
			for (size_t k = 0; k < std::min(Front.size(), std::max<size_t>(Taken, 1)); ++k)
				Fight.WinnerDead += Fighting(Camps[static_cast<size_t>(Front[Front.size() - 1 - k])], Deadly * 0.4);
			bool CapitalTaken = false;
			for (size_t k = 0; k < std::min(Lost.size(), Taken + (Fight.Siege ? 1 : 0)); ++k)
			{
				Camp& C = Camps[static_cast<size_t>(Lost[k])];
				if (k == 0) Fight.Place = C.Words[3], Fight.Lat = C.Lat, Fight.Lon = C.Lon;
				Fight.LoserDead += Fighting(C, Deadly);
				if (k >= Taken) continue; // The besieged city starves and bleeds, but holds.
				CapitalTaken = CapitalTaken || C.Id == Lose.Capital;
				// Some flee toward their own capital, the rest are taken.
				if (C.Id != Lose.Capital && Lose.Bands > static_cast<int>(Taken) + 1 && Dice.Chance(0.3))
				{
					const double La = C.Lat + (Lose.Lat - C.Lat) * 0.5, Lo = C.Lon + (Lose.Lon - C.Lon) * 0.5;
					if (std::abs(Lo - C.Lon) < 90.0 && LivableFor(C.Kind, La, Lo, Fishes(C)))
					{
						GridRemove(Lost[k]);
						C.Lat = La, C.Lon = Lo;
						GridAdd(Lost[k]);
						C.DaysHere = 0;
						Fight.Refugees += static_cast<int>(C.Members.size());
						continue;
					}
				}
				C.State = Win.Id, Lose.LastLoss = 3;
				Win.Treasury += 0.5f * C.Store, C.Store *= 0.5f; // Plunder.
			}
			WarDead += Fight.WinnerDead + Fight.LoserDead, Refugees += Fight.Refugees;
			NoteBattle(Fight, Win.Tier >= Kingdom || Lose.Tier >= Kingdom);
			int Moved = 0;
			for (size_t k = 0; k < Taken; ++k) Moved += Camps[static_cast<size_t>(Lost[k])].State == Win.Id;
			Lose.Bands -= Moved, Win.Bands += Moved;
			const std::string WinName = StateName(Win), LoseName = StateName(Lose);
			if (CapitalTaken || Lose.Bands <= 1)
			{
				for (size_t k = 0; k < Lost.size(); ++k) Camps[static_cast<size_t>(Lost[k])].State = Win.Id;
				Win.Bands += Lose.Bands, Lose.Bands = 0;
				TakeOver(Win, Lose);
				Lose.Conquests = -1; // Marks it as conquered, not fallen.
				Win.Conquests += 1, Win.Enemy = 0, Win.WarYears = 0;
				std::string T = WinName + " conquers " + LoseName + (Win.Ruler ? " under " + PersonName(Win.RulerName) : std::string());
				T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
				if (Win.Tier >= Kingdom || Lose.Tier >= Kingdom) AddEvent(T);
				if (const Npc* R = Find(Win.Ruler); R && Win.Tier >= Kingdom) Remember(*R, "led " + WinName + " to conquer " + LoseName);
			}
			else if (A.WarYears >= 2 && Dice.Chance(((A.Laws.empty() && B->Laws.empty()) ? 0.15 : 0.3) * (InLeague(A) && InLeague(*B) ? 2.0 : 1.0)))
			{
				A.Enemy = 0, B->Enemy = 0, A.WarYears = 0, B->WarYears = 0;
				if (A.Tier >= Kingdom && B->Tier >= Kingdom) AddEvent("Peace between " + StateName(A) + " and " + StateName(*B));
			}
		}

		// Neighbours meet: wars begin between strangers, alliances between those who share tongue or gods.
		Of = TallyStates();
		const auto Fighters = StateWill(Action::Fight); // Peoples whose grown-ups choose to raid start more wars.
		for (size_t s = 0; s < States.size(); ++s)
		{
			Polity& A = States[s];
			const auto FW = Fighters.find(A.Id);
			const double Warlike = 1.0 + 5.0 * (FW == Fighters.end() ? 0.0f : FW->second);
			const std::vector<int>& Mine = Of[A.Id];
			if (Mine.empty() || !Dice.Chance(0.3)) continue;
			const Camp& Edge = Camps[static_cast<size_t>(Mine[std::min(Mine.size() - 1, static_cast<size_t>(Dice.Uniform() * static_cast<double>(Mine.size())))])];
			for (int N : CampSlotsNear(Edge.Lat, Edge.Lon, 100.0))
			{
				const Camp& O = Camps[static_cast<size_t>(N)];
				Polity* B = O.State && O.State != A.Id ? StateById(O.State) : nullptr;
				if (!B || B->Bands == 0) continue;
				const bool Allied = std::find(A.Allies.begin(), A.Allies.end(), B->Id) != A.Allies.end();
				const bool Kin = Understand(Edge, O), SameGods = A.Faith && A.Faith == B->Faith;
				if (!A.Enemy && !B->Enemy && !Allied && !Deterred(A, *B) && Dice.Chance(0.04 * Warlike * (Kin ? 1.0 : 2.0) * (SameGods ? 1.0 : 2.0) * (A.Laws.empty() ? 1.0 : 0.5) * (InLeague(A) && InLeague(*B) ? 0.5 : 1.0)))
					StartWar(A, *B);
				else if (!Allied && A.Enemy != B->Id && (Kin || SameGods) && A.Allies.size() < 4 && B->Allies.size() < 4 && Dice.Chance(0.03))
					Ally(A, *B);
				break;
			}
		}

		Trade();
		Voyages();
		GlobalAge();
		HoldWorldGames();

		// New chiefdoms, where a band that farms or lives in a village leads others close by that
		// speak its tongue or share its gods.
		for (size_t c = 0; c < Camps.size(); ++c)
		{
			Camp& C = Camps[c];
			if (C.State || C.Kind != 0 || C.Members.size() < 20 || !C.Leader || !(Has(C.Known, Villages) || Has(C.Known, Farming)) || !Dice.Chance(0.02))
				continue;
			std::vector<int> Follow;
			for (int N : CampSlotsNear(C.Lat, C.Lon, 60.0))
			{
				const Camp& O = Camps[static_cast<size_t>(N)];
				if (static_cast<size_t>(N) != c && !O.State && O.Kind == 0 && !O.Members.empty() &&
					(Understand(C, O) || (!C.Faith.empty() && Shares(O, C.Faith.front()))))
					Follow.push_back(N);
			}
			if (Follow.size() < 2) continue;
			Polity& S = FoundState(static_cast<int>(c), Find(C.Leader), Chiefdom);
			for (int N : Follow) Camps[static_cast<size_t>(N)].State = S.Id, S.Members += static_cast<int>(Camps[static_cast<size_t>(N)].Members.size());
			S.Bands += static_cast<int>(Follow.size());
			NoteState(S, "");
		}
		// Bands near a state join it, drawn by shared speech, gods, trade and its might.
		for (size_t c = 0; c < Camps.size(); ++c)
		{
			Camp& C = Camps[c];
			if (States.empty()) break;
			if (C.State || C.Kind != 0 || C.Members.empty() || !Dice.Chance(0.2)) continue;
			for (int N : CampSlotsNear(C.Lat, C.Lon, 80.0))
			{
				const Camp& O = Camps[static_cast<size_t>(N)];
				const Polity* S = O.State ? StateById(O.State) : nullptr;
				if (!S) continue;
				if (DistanceKm(C.Lat, C.Lon, S->Lat, S->Lon) <= StateReachKm(*S))
				{
					const double Pull = 0.5 + (Understand(C, O) ? 1.0 : 0.0) + (Shares(C, S->Faith) ? 1.0 : 0.0) + (C.Neighbour == O.Id ? 0.5 : 0.0) + 0.5 * S->Tier;
					if (Dice.Chance(0.05 * Pull)) C.State = S->Id;
				}
				break;
			}
		}

		WearLand();
		// States left with no bands fall.
		Of = TallyStates();
		for (const Polity& S : States)
			if (S.Bands == 0 && S.Tier >= Kingdom && S.Conquests >= 0)
			{
				// Bands leave by drift, revolt or migration only from outside the capital, so unless war took it, the capital's own people dwindled last.
				static const char* How[5] = {"its capital's people died out or scattered", "its far bands drifted away and then its capital's people dwindled",
					"its bands rose in revolt and then its capital's people dwindled", "its bands and its capital were lost in war",
					"its people moved away for a better life and its capital dwindled"};
				std::string T = StateName(S) + " falls, " + std::to_string(static_cast<int>(Year - S.Founded)) + " years after it was founded: " + How[std::min<int>(S.LastLoss, 4)];
				T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
				Events.push_back({Eco->Years(), T});
				AddHistory(HistoryEntry::CultureFalls, 2.0f + S.Tier + static_cast<float>(std::min(4.0, (Year - S.Founded) / 150.0)),
					T + ". Its people had held that " + CustomText(0, S.RuleBy) + "; its ruins are left to the earth");
				if (const int Fact = static_cast<int>(Dice.Next() % 3); Fact == 0) LeaveRelic(S, 5, 0, S.RuleBy, CustomText(0, S.RuleBy));
				else if (Fact == 1) LeaveRelic(S, 5, 1, S.Dead, CustomText(1, S.Dead));
				else LeaveRelic(S, 5, 2, S.Strangers, CustomText(2, S.Strangers));
				static const int Letters = SkillNamed("writing"), Press = SkillNamed("printing");
				if (Has(S.Known, Letters))
				{
					if (S.Faith && S.Faith <= BeliefLog.size() && Dice.Chance(0.5)) LeaveRelic(S, Has(S.Known, Press) ? 4 : 0, 3, 0, GodsFact(S.Faith));
					else LeaveRelic(S, Has(S.Known, Press) ? 4 : 0, 1, S.Dead, CustomText(1, S.Dead));
				}
			}
		for (const Polity& S : States)
			if (S.Bands == 0) Ruins |= S.Written; // Its books outlast it, waiting in the ruins.
		States.erase(std::remove_if(States.begin(), States.end(), [](const Polity& S) { return S.Bands == 0; }), States.end());
		Unearth();
		for (Polity& S : States)
		{
			if (S.Enemy && !StateById(S.Enemy)) S.Enemy = 0, S.WarYears = 0;
			S.Allies.erase(std::remove_if(S.Allies.begin(), S.Allies.end(), [&](uint32_t A) { return !StateById(A); }), S.Allies.end());
		}
		while (static_cast<int>(States.size()) >= NextStateMark)
		{
			AddEvent(std::to_string(NextStateMark) + " states in the world at once");
			NextStateMark *= 2;
		}
		BurnFuel();
		// The first city to reach 100, 1,000, 10,000 people and on.
		for (const Polity& S : States)
			while (S.City && S.CapitalPeople >= NextCityMark)
			{
				AddEvent("The city of " + PersonName(S.City) + " in " + StateName(S) + " is the first with " + std::to_string(NextCityMark) + " people");
				NextCityMark *= 10;
			}
	}

	// The nearest band of another state to a state's capital, and that state.
	Polity* NearestOther(const Polity& S)
	{
		for (int N : CampSlotsNear(S.Lat, S.Lon, std::max(ReachKm(S.Tier, false), TradeKm(S))))
			if (Camps[static_cast<size_t>(N)].State && Camps[static_cast<size_t>(N)].State != S.Id)
				if (Polity* O = StateById(Camps[static_cast<size_t>(N)].State)) return O;
		return nullptr;
	}

	// What a thinking mind chose to do with its power, if the world lets it; one note for the log.
	std::string DoDeed(const Npc& P, int Slot, const std::string& Deed, std::string Law, const std::string& Thought)
	{
		if (Deed.empty()) return "";
		Camp& C = Camps[static_cast<size_t>(Slot)];
		Polity* S = C.State ? StateById(C.State) : nullptr;
		const bool Rules = S && S->Ruler == P.Id;
		const std::string Name = PersonName(P.Name);
		auto Quote = [&] { return Thought.empty() ? std::string() : ": \"" + Thought + "\""; };
		if (Rules && Deed == "trade")
		{
			Polity* Best = nullptr;
			double BestKm = TradeKm(*S);
			for (Polity& B : States)
				if (B.Id != S->Id && B.Bands > 0 && DistanceKm(S->Lat, S->Lon, B.Lat, B.Lon) < BestKm &&
					std::find(S->Partners.begin(), S->Partners.end(), B.Id) == S->Partners.end())
					Best = &B, BestKm = DistanceKm(S->Lat, S->Lon, B.Lat, B.Lon);
			if (!Best || !OpenRoute(*S, *Best)) return " | seeks trade, but finds no one new within reach";
			Remember(P, "opened trade between " + StateName(*S) + " and " + StateName(*Best) + Quote());
			return " | DEED: opens trade with " + StateName(*Best);
		}
		if (Rules && (Deed == "war" || Deed == "ally"))
		{
			Polity* O = NearestOther(*S);
			if (!O) return " | wants to " + Deed + ", but no other state is near";
			const bool Friends = std::find(S->Allies.begin(), S->Allies.end(), O->Id) != S->Allies.end();
			const std::string Them = StateName(*O);
			if (Deed == "war")
			{
				if (S->Enemy || O->Enemy || Friends) return " | wants war on " + Them + ", but cannot now";
				StartWar(*S, *O);
				Remember(P, "led " + StateName(*S) + " to war against " + Them + Quote());
				return " | DEED: goes to war with " + Them;
			}
			if (Friends || S->Enemy == O->Id || S->Allies.size() >= 4 || O->Allies.size() >= 4) return " | seeks an alliance with " + Them + ", but cannot now";
			Ally(*S, *O);
			return " | DEED: allies with " + Them;
		}
		if (Rules && Deed == "peace")
		{
			Polity* E = StateById(S->Enemy);
			if (!E) return " | seeks peace, but there is no war";
			S->Enemy = E->Enemy = 0, S->WarYears = E->WarYears = 0;
			AddEvent(Name + " makes peace between " + StateName(*S) + " and " + StateName(*E));
			return " | DEED: makes peace with " + StateName(*E);
		}
		if (Rules && Deed == "city")
		{
			static const int Cities = SkillNamed("cities"), Villages = SkillNamed("villages");
			if (S->City) return " | the capital is already a city";
			if (!Has(C.Known, Cities) && !Has(C.Known, Villages)) return " | dreams of a city, but nobody here knows how to build one";
			S->Capital = C.Id;
			S->City = static_cast<uint16_t>(C.Words[2] * 977u + S->Id * 31u + 1u);
			const std::string T = Name + " builds the city of " + PersonName(S->City) + " as the capital of " + StateName(*S);
			AddEvent(T);
			Remember(P, "built the city of " + PersonName(S->City) + Quote());
			return " | DEED: builds the city of " + PersonName(S->City);
		}
		if (Rules && (Deed == "school" || Deed == "library"))
		{
			static const int Writing = SkillNamed("writing");
			if (!Has(S->Known, Writing)) return " | wants a " + Deed + ", but nobody in the state can write";
			if (Deed == "library" && !S->City) return " | wants a library, but there is no city to keep it";
			const bool School = Deed == "school";
			uint16_t& N = School ? S->Schools : S->Libraries;
			const std::string T = Name + " opens a " + Deed + " in " + StateName(*S);
			if (School && !AnySchool) AnySchool = true, AddEvent("The first school in the world: " + T);
			else if (!School && !AnyLibrary) AnyLibrary = true, AddEvent("The first library in the world: " + T);
			++N;
			if (!School) S->Written |= S->Known;
			Remember(P, "opened a " + Deed + " in " + StateName(*S) + Quote());
			return " | DEED: opens a " + Deed;
		}
		if (Rules && Deed == "law")
		{
			if (Law.size() > 160) Law.resize(160);
			if (Law.find(' ') == std::string::npos) Law.clear(); // A one-word "law" (often just "law") says nothing.
			if (Law.empty()) return " | wants to give a law, but says none";
			if (S->Laws.size() >= 5) S->Laws.erase(S->Laws.begin());
			S->Laws.push_back(Law + " (given by " + Name + ")");
			if (S->Tier >= Kingdom) LeaveRelic(*S, 6, 4, 0, "\"" + Law + "\"");
			if (!AnyLaw) AnyLaw = true, AddEvent(Name + " of " + StateName(*S) + " gives the first law: \"" + Law + "\"");
			Remember(P, "gave " + StateName(*S) + " the law: \"" + Law + "\"");
			return " | DEED: gives the law \"" + Law + "\"";
		}
		if (S && !Rules && Deed == "rebel")
		{
			if (C.Id == S->Capital) return " | wants to rebel, but lives in the capital";
			BreakAway(Slot, &P, "rises up");
			return " | DEED: rebels and founds " + StateName(*StateById(C.State));
		}
		if (S && !Rules && Deed == "revolt")
		{
			if (S->Gov == Republic || S->Gov == Democracy) return " | wants a revolution, but the people already choose their rulers";
			auto It = CampSlots.find(S->Capital);
			if (It == CampSlots.end() || S->Inequality < 2.0f || !Dice.Chance(0.3)) return " | calls for revolution, but too few rise";
			Revolt(*S, Camps[static_cast<size_t>(It->second)], &P);
			return " | DEED: leads a revolution";
		}
		if (S && !Rules && Deed == "preach")
		{
			if (C.Faith.empty() || S->Faith == C.Faith.front()) return " | preaches, but the state already shares these beliefs";
			if (!Dice.Chance(0.3)) return " | preaches, but few listen";
			S->Faith = C.Faith.front();
			const BeliefRecord& B = BeliefLog[S->Faith - 1];
			AddEvent(Name + ", a prophet, turns " + StateName(*S) + " to the belief \"" + SayWord(B.Word) + "\" (" + BeliefGloss(B.Subject, B.Claim, B.Practice) + ")");
			Remember(P, "was a prophet who turned " + StateName(*S) + " to their band's beliefs" + Quote());
			return " | DEED: a prophet; the state takes up their beliefs";
		}
		if (!S && Deed == "found" && C.Leader == P.Id)
		{
			std::vector<int> Follow;
			for (int N : CampSlotsNear(C.Lat, C.Lon, 60.0))
				if (N != Slot && !Camps[static_cast<size_t>(N)].State && Camps[static_cast<size_t>(N)].Kind == C.Kind && Understand(C, Camps[static_cast<size_t>(N)])) Follow.push_back(N);
			if (Follow.empty()) return " | wants to unite the bands, but none near will follow";
			Polity& New = FoundState(Slot, &P, Chiefdom);
			for (int N : Follow) Camps[static_cast<size_t>(N)].State = New.Id, New.Members += static_cast<int>(Camps[static_cast<size_t>(N)].Members.size());
			New.Bands += static_cast<int>(Follow.size());
			const std::string T = StateName(New);
			NoteState(New, Name + " unites " + std::to_string(New.Bands) + " bands into " + T, true);
			Remember(P, "united the bands around them into " + T + Quote());
			return " | DEED: founds " + T;
		}
		return " | REFUSED deed \"" + Deed + "\": not something they can do";
	}

	// How far a state's merchants reach, in km.
	static double TradeKm(const Polity& S)
	{
		static const int Roads = SkillNamed("roads"), Wheel = SkillNamed("the wheel"), Ships = SkillNamed("sailing ships"), Rail = SkillNamed("railways"),
			Flight = SkillNamed("flight");
		double Km = 300.0 * (Has(S.Known, Roads) ? 2.0 : 1.0) * (Has(S.Known, Wheel) ? 1.5 : 1.0);
		if (Has(S.Known, Ships)) Km = std::max(Km, 3000.0);
		if (Has(S.Known, Rail)) Km = std::max(Km, 6000.0);
		if (Has(S.Known, Flight)) Km = 20000.0;
		return Km;
	}
	bool OpenRoute(Polity& A, Polity& B)
	{
		if (A.Id == B.Id || A.Enemy == B.Id || A.Partners.size() >= 6 || B.Partners.size() >= 6 ||
			std::find(A.Partners.begin(), A.Partners.end(), B.Id) != A.Partners.end())
			return false;
		A.Partners.push_back(B.Id), B.Partners.push_back(A.Id);
		const double Km = DistanceKm(A.Lat, A.Lon, B.Lat, B.Lon);
		auto Cap = [](std::string T) { T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0]))); return T; };
		if (!AnyRoute)
			AnyRoute = true, AddEvent("The first trade route: " + StateName(A) + " and " + StateName(B) + " trade goods across " + std::to_string(static_cast<int>(Km)) + " km");
		else if (Km > 1000.0 && !AnySeaRoute && Eco->IsLand(A.Lat, A.Lon) && !Eco->IsLand((A.Lat + B.Lat) / 2.0, (A.Lon + B.Lon) / 2.0))
			AnySeaRoute = true, AddEvent("The first trade across the sea: " + Cap(StateName(A)) + "'s ships reach " + StateName(B) + ", " + std::to_string(static_cast<int>(Km)) + " km away");
		return true;
	}

	// Once a year: states open trade with neighbours within their merchants' reach; goods earn both
	// sides wealth, food flows from plenty to want, and each learns what the other knows.
	void Trade()
	{
		static const int Money = SkillNamed("money");
		for (Polity& A : States)
		{
			A.Heard = A.Known;
			// Routes close with war, distance or a partner's fall.
			A.Partners.erase(std::remove_if(A.Partners.begin(), A.Partners.end(), [&](uint32_t P)
			{
				const Polity* B = StateById(P);
				return !B || B->Bands == 0 || A.Enemy == P || DistanceKm(A.Lat, A.Lon, B->Lat, B->Lon) > 1.5 * std::max(TradeKm(A), TradeKm(*B));
			}), A.Partners.end());
		}
		const auto Traders = StateWill(Action::Trade); // Peoples who like to trade open more routes.
		for (Polity& A : States)
		{
			const auto W = Traders.find(A.Id);
			if (A.Bands == 0 || A.Partners.size() >= 6 || !Dice.Chance(std::min(0.8, 0.2 * (1.0 + 5.0 * (W == Traders.end() ? 0.0f : W->second))))) continue;
			Polity* Best = nullptr;
			double BestKm = TradeKm(A);
			for (Polity& B : States)
			{
				if (B.Id == A.Id || B.Bands == 0 || std::find(A.Partners.begin(), A.Partners.end(), B.Id) != A.Partners.end()) continue;
				const double Km = DistanceKm(A.Lat, A.Lon, B.Lat, B.Lon);
				if (Km < BestKm && Km < TradeKm(B)) Best = &B, BestKm = Km;
			}
			if (Best) OpenRoute(A, *Best);
		}
		for (Polity& A : States)
			for (uint32_t P : A.Partners)
			{
				Polity* B = StateById(P);
				if (!B || A.Id > B->Id) continue; // Each route once.
				const double Goods = 0.01 * std::sqrt(static_cast<double>(A.Members) * B->Members) * (Has(A.Known | B->Known, Money) ? 2.0 : 1.0);
				A.Wealth += Goods, B->Wealth += Goods, TradeThisYear += Goods;
				A.Heard |= B->Known, B->Heard |= A.Known;
				auto IA = CampSlots.find(A.Capital), IB = CampSlots.find(B->Capital);
				if (IA == CampSlots.end() || IB == CampSlots.end()) continue;
				Camp& CA = Camps[static_cast<size_t>(IA->second)];
				Camp& CB = Camps[static_cast<size_t>(IB->second)];
				const float Move = 0.05f * (CA.Store - CB.Store);
				CA.Store -= Move, CB.Store += Move;
			}
		WorldTrade = TradeThisYear, TradeThisYear = 0.0;
	}

	void StartWar(Polity& A, Polity& B, bool Bloc = true)
	{
		A.Enemy = B.Id, B.Enemy = A.Id, A.WarYears = B.WarYears = 0;
		// Alliances drag their members in: each free ally of one side takes on a free ally of the other.
		if (Bloc)
			for (uint32_t XA : A.Allies)
				for (uint32_t YB : B.Allies)
				{
					Polity* X = StateById(XA);
					Polity* Y = StateById(YB);
					if (X && Y && X != Y && !X->Enemy && !Y->Enemy && X != &B && Y != &A) StartWar(*X, *Y, false);
				}
		if (A.Tier >= Kingdom || B.Tier >= Kingdom)
		{
			std::string T = StateName(A) + " goes to war with " + StateName(B);
			T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
			AddEvent(T);
		}
	}
	void Ally(Polity& A, Polity& B)
	{
		A.Allies.push_back(B.Id), B.Allies.push_back(A.Id);
		if (A.Tier >= Kingdom && B.Tier >= Kingdom)
		{
			std::string T = StateName(A) + " and " + StateName(B) + " become allies";
			T[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(T[0])));
			AddEvent(T);
		}
	}

	void CheckFirsts()
	{
		const int Count = AliveOfKind(0);
		while (Count >= NextPopulationMark)
		{
			AddEvent("The people number " + std::to_string(NextPopulationMark));
			NextPopulationMark = NextPopulationMark < 100 ? 100 : (NextPopulationMark < 250 ? 250 : (NextPopulationMark < 500 ? 500 : NextPopulationMark * 2));
		}
		const int BandsNow = static_cast<int>(std::count_if(Camps.begin(), Camps.end(), [](const Camp& C) { return C.Kind == 0 && !C.Members.empty(); }));
		while (BandsNow >= NextBandMark)
		{
			AddEvent(NextBandMark == 2 ? "The people split into two separate bands" : std::to_string(NextBandMark) + " separate bands");
			NextBandMark = NextBandMark < 5 ? 5 : NextBandMark * 2;
		}
		while (HighestGeneration >= NextGenerationMark)
		{
			AddEvent(NextGenerationMark == 1 ? "The first generation born in the world" : "Generation " + std::to_string(NextGenerationMark) + " is born");
			NextGenerationMark = NextGenerationMark < 2 ? 2 : (NextGenerationMark < 5 ? 5 : (NextGenerationMark < 10 ? 10 : NextGenerationMark * 2));
		}
		for (const Camp& C : Camps)
		{
			if (C.Kind == 0) NoteRegion(C.Lat, C.Lon, C.Members.empty() ? nullptr : &Npcs[C.Members[0]]);
		}
		for (const Npc& P : Npcs)
		{
			if (P.Kind == 0 && P.AgeYears() >= NextAgeMark)
			{
				AddEvent("First NPC to live to " + std::to_string(NextAgeMark));
				NextAgeMark += 10;
			}
		}
	}
};

} // namespace earth

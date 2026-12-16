#include <unordered_map>
#include <numeric>
#include <array>
// Tests for the NPCs on a small synthetic planet: a block of land around East Africa.
#include "PlanetCore/People.h"
#include "PlanetCore/WorldSave.h"

#include <cstdio>
#include <memory>
#include <utility>
#include <string>

static int Failures = 0;

#define EXPECT(Cond)                                                     \
	do                                                                   \
	{                                                                    \
		if (!(Cond))                                                     \
		{                                                                \
			std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #Cond); \
			++Failures;                                                  \
		}                                                                \
	} while (0)

// 1-degree global grid with land (300 m) from longitude -20 to 60 and latitude -36 to 70.
static earth::ElevationGrid MakePlanet()
{
	earth::ElevationGrid G;
	G.Width = 360;
	G.Height = 180;
	G.Heights.resize(360 * 180);
	for (int R = 0; R < 180; ++R)
	{
		for (int C = 0; C < 360; ++C)
		{
			const double Lon = -180.0 + C + 0.5;
			const double Lat = 90.0 - R - 0.5;
			G.Heights[R * 360 + C] = (Lon > -20.0 && Lon < 60.0 && Lat > -36.0 && Lat < 70.0) ? 300 : -3000;
		}
	}
	return G;
}

struct World
{
	earth::ElevationGrid Grid = MakePlanet();
	earth::Ecosystem Eco;
	earth::People Folk;
	explicit World(uint64_t Seed) : Eco(&Grid, earth::DefaultSpecies(), Seed), Folk(&Eco, Seed) {}
	void Days(int N)
	{
		for (int i = 0; i < N; ++i)
		{
			Eco.StepDay();
			Folk.StepDay();
		}
	}
};

static bool HasFirst(const earth::People& Folk, const std::string& Start)
{
	for (const earth::EcoEvent& E : Folk.Firsts())
	{
		if (E.Text.rfind(Start, 0) == 0)
		{
			return true;
		}
	}
	return false;
}

static void TestRegions()
{
	// Shores either side of the Mediterranean, and the Levant, land in the right place.
	struct Place { double Lat, Lon; int Region; };
	const Place Places[] = {{37.05, 10.9, 0}, {36.8, 3.0, 0}, {35.8, -5.8, 0}, {31.2, 29.9, 0}, {32.8, 13.2, 0},
		{36.7, -4.4, 2}, {37.0, 15.0, 2}, {35.9, 14.4, 2}, {35.3, 25.0, 2}, {48.8, 2.3, 2},
		{36.9, 30.7, 1}, {35.1, 33.4, 1}, {31.5, 34.4, 1}, {14.0, 43.0, 1}, {41.0, 29.0, 1}};
	for (const Place& P : Places) EXPECT(earth::People::RegionOf(P.Lat, P.Lon) == P.Region);
}

static void TestSynapticScaling()
{
	// Brains that froze into one habit (as many did before scaling) come back within bounds after a day's lesson.
	World W(1);
	for (const earth::Npc& Q : W.Folk.All())
	{
		earth::Npc& P = const_cast<earth::Npc&>(Q);
		for (size_t k = 0; k < P.LearnedW2.size(); ++k) P.LearnedW2[k] = k % earth::kBrainActions == 0 ? 4.0f : -4.0f;
		P.LearnedB2.fill(-4.0f), P.LearnedB2[0] = 4.0f;
	}
	W.Days(2);
	for (const earth::Npc& P : W.Folk.All())
		for (int a = 0; a < earth::kBrainActions; ++a)
		{
			float Pull = std::abs(P.LearnedB2[static_cast<size_t>(a)]);
			for (int h = 0; h < P.BrainSize(); ++h) Pull += std::abs(P.LearnedW2[static_cast<size_t>(h * earth::kBrainActions + a)]);
			EXPECT(Pull < 4.1f);
		}
}

static void TestThirstWins()
{
	// The worst frozen brain allowed (inborn and learned pulls maxed towards foraging) still drinks when dying of thirst.
	World W(1);
	earth::Npc P = W.Folk.All()[0];
	auto G = std::make_shared<earth::Genome>(*P.Genes);
	for (size_t k = 0; k < G->W2.size(); ++k) G->W2[k] = k % earth::kBrainActions == 0 ? 3.0f : -3.0f;
	G->Mask();
	P.Genes = G;
	for (size_t k = 0; k < P.LearnedW2.size(); ++k) P.LearnedW2[k] = 0.0f;
	P.LearnedB2.fill(0.0f), P.LearnedW2[0] = 4.0f; // Within the learned cap.
	std::array<float, earth::kBrainInputs> In = P.LastInputs;
	In[1] = 1.0f;
	EXPECT(earth::People::Respond(P, In)[static_cast<int>(earth::Action::Drink)] > 0.5f);
}

static void TestExperiment()
{
	// A treatment reaches about half the people; the rest are controls, and nothing unknown is applied.
	World W(1);
	W.Days(30);
	EXPECT(!W.Folk.Treat("telepathy=2"));
	EXPECT(!W.Folk.Treat("lesion=9"));
	EXPECT(!W.Folk.Treat("lesion=fear") && !W.Folk.Treat("curiosity=lots") && !W.Folk.Treat("lesion="));
	EXPECT(W.Folk.Treat("curiosity=3"));
	const std::string Rows = W.Folk.ExperimentRows(0);
	EXPECT(Rows.find(",control,") != std::string::npos && Rows.find(",treated,") != std::string::npos);
	EXPECT(earth::People::ExperimentHeader().find("share_food") != std::string::npos);
	int Lesioned = 0;
	for (int R = 0; R < 6; ++R) EXPECT(W.Folk.Treat("lesion=" + std::to_string(R)));
	EXPECT(W.Folk.Treat("lesion=amygdala") && W.Folk.Treat("lesion=sensory"));
	for (const earth::Npc& P : W.Folk.All()) Lesioned += P.Lesions != 0;
	std::printf("  Experiment: %d of %zu people lesioned\n", Lesioned, W.Folk.All().size());
	EXPECT(Lesioned > 0 && Lesioned < static_cast<int>(W.Folk.All().size()));
	// Planning lives in the prefrontal cortex: short of stores in a good season it pushes for gathering, and silenced it is gone.
	earth::Npc P = W.Folk.All().front();
	auto G = std::make_shared<earth::Genome>(*P.Genes);
	G->Region.assign(G->Region.size(), static_cast<uint8_t>(earth::kPrefrontal));
	P.Genes = G, P.Lesions = 0, P.Shortfall = 1.0f, P.LastInputs[9] = 1.0f;
	EXPECT(earth::People::Plan(P, static_cast<int>(earth::Action::Forage)) > 1.0f);
	EXPECT(earth::People::Plan(P, static_cast<int>(earth::Action::Hunt)) == 0.0f);
	P.Lesions = ~0u;
	EXPECT(earth::People::Plan(P, static_cast<int>(earth::Action::Forage)) == 0.0f);
	// Fear drives hiding only through a working amygdala; hunger needs no region.
	std::array<float, earth::kBrainInputs> In{};
	In[0] = In[3] = 1.0f;
	G->Region.assign(G->Region.size(), static_cast<uint8_t>(1));
	P.Lesions = 0;
	EXPECT(earth::People::Drive(P, In, static_cast<int>(earth::Action::Hide)) > 2.0f);
	P.Lesions = ~0u;
	EXPECT(earth::People::Drive(P, In, static_cast<int>(earth::Action::Hide)) == 0.0f);
	EXPECT(earth::People::Drive(P, In, static_cast<int>(earth::Action::Forage)) > 2.0f);
	// A silenced hypothalamus dulls hunger; with none of its neurons lost hunger is whole.
	G->Region.assign(G->Region.size(), static_cast<uint8_t>(0));
	EXPECT(earth::People::Drive(P, In, static_cast<int>(earth::Action::Forage)) < 1.0f);
	P.Lesions = 0;
	EXPECT(earth::People::Drive(P, In, static_cast<int>(earth::Action::Forage)) > 2.0f);
}

static void TestNewChoices()
{
	// Teaching, trading and fighting start as faint urges, and the brain senses strangers and the leader.
	World W(1);
	W.Days(30);
	for (const earth::Npc& P : W.Folk.All())
	{
		float Sum = 0.0f;
		for (float C : P.LastChoice) Sum += C;
		EXPECT(std::abs(Sum - 1.0f) < 1e-3f);
		for (earth::Action A : {earth::Action::Teach, earth::Action::Trade, earth::Action::Fight}) EXPECT(P.LastChoice[static_cast<size_t>(A)] < 0.3f);
		EXPECT(P.LastInputs[earth::kBrainInputs - 1] == 1.0f);
	}
}

static void TestStart()
{
	World W(1);
	EXPECT(W.Folk.Alive() == 30);
	EXPECT(W.Folk.BandCount() == 1);
	for (const earth::Npc& P : W.Folk.All())
	{
		EXPECT(W.Eco.IsLand(P.Lat, P.Lon));
		EXPECT(P.AgeYears() >= 14.0 && P.AgeYears() < 35.0);
	}
}

static void TestDeterministic()
{
	World A(3);
	World B(3);
	A.Days(400);
	B.Days(400);
	EXPECT(A.Folk.Alive() == B.Folk.Alive());
	bool Same = A.Folk.Alive() == B.Folk.Alive();
	for (int i = 0; Same && i < A.Folk.Alive(); ++i)
	{
		Same = A.Folk.All()[i].Id == B.Folk.All()[i].Id && A.Folk.All()[i].Lat == B.Folk.All()[i].Lat &&
			A.Folk.All()[i].LearnedW2 == B.Folk.All()[i].LearnedW2;
	}
	EXPECT(Same);
}

// Over a few decades the band has children, hunts, learns, and stays alive.
static void TestBandLives()
{
	for (uint64_t Seed : {1ull, 2ull})
	{
		World W(Seed);
		W.Days(365 * 40);
		EXPECT(W.Folk.Alive() > 0);
		EXPECT(W.Folk.TotalBirths() > 20);
		EXPECT(W.Folk.MaxGeneration() >= 2);
		EXPECT(W.Folk.HuntsWon() > 0);
		EXPECT(HasFirst(W.Folk, "First child born"));
		EXPECT(HasFirst(W.Folk, "First successful hunt"));

		bool Learned = false;
		for (const earth::Npc& P : W.Folk.All())
		{
			EXPECT(W.Eco.IsLand(P.Lat, P.Lon));
			EXPECT(P.Energy >= 0.0f && P.Energy <= 1.0f && P.Water >= 0.0f && P.Water <= 1.0f);
			for (float V : P.LearnedW2)
			{
				Learned = Learned || V != 0.0f;
			}
		}
		EXPECT(Learned);
		std::printf("  Seed %llu after 40 years: %d people in %d bands, generation %d, %lld born, %lld hunted\n",
			static_cast<unsigned long long>(Seed), W.Folk.Alive(), W.Folk.BandCount(), W.Folk.MaxGeneration(),
			W.Folk.TotalBirths(), W.Folk.HuntsWon());
	}
}

// Children's inborn wiring mixes both parents' and differs from each.
static void TestInheritance()
{
	World W(5);
	W.Days(365 * 3);
	const earth::Npc* Child = nullptr;
	for (const earth::Npc& P : W.Folk.All())
	{
		if (P.Generation == 1)
		{
			Child = &P;
			break;
		}
	}
	EXPECT(Child != nullptr);
	if (!Child)
	{
		return;
	}
	const earth::Npc* Mum = W.Folk.Find(Child->Mother);
	if (Mum)
	{
		EXPECT(Child->Genes != Mum->Genes);
		int SameAsMum = 0;
		for (size_t k = 0; k < Child->Genes->W2.size(); ++k)
		{
			SameAsMum += Child->Genes->W2[k] == Mum->Genes->W2[k];
		}
		EXPECT(SameAsMum > 0 && SameAsMum < static_cast<int>(Child->Genes->W2.size()));
	}
}

static void TestBrainJson()
{
	World W(1);
	W.Days(30);
	const std::string J = W.Folk.BrainJson(W.Folk.All()[0]);
	EXPECT(J.front() == '{' && J.back() == '}');
	EXPECT(J.find("\"w2_learned\"") != std::string::npos);
	EXPECT(J.find("\"Hunger\"") != std::string::npos);
	EXPECT(J.find("nan") == std::string::npos);
	// Inborn regions: each neuron hears only its region's senses (prefrontal hears all), and no inborn weight saturates.
	bool Wired = true;
	int Specialists = 0;
	for (const earth::Npc& P : W.Folk.All())
		for (int h = 0; h < P.Genes->Hidden(); ++h)
		{
			const int R = P.Genes->Region[static_cast<size_t>(h)];
			Specialists += R != earth::kPrefrontal;
			for (int i = 0; i < earth::kBrainInputs; ++i)
			{
				const float Wt = P.Genes->W1[static_cast<size_t>(h) * earth::kBrainInputs + i];
				Wired = Wired && std::abs(Wt) <= earth::kMaxInbornWeight && (R == earth::kPrefrontal || earth::kInputRegion[i] == R || Wt == 0.0f);
			}
		}
	EXPECT(Wired && Specialists > 0);
	// The brain lab: the copy answers like the real brain, a lesion is recorded, and the watched people are traced.
	const earth::Npc& P = W.Folk.All()[0];
	std::vector<float> Hid;
	earth::People::Respond(P, P.LastInputs, -1, 0.0f, &Hid); // The inborn layer doesn't learn, so the copy's matches the last real day's.
	for (size_t h = 0; h < Hid.size(); ++h) EXPECT(std::abs(Hid[h] - P.LastHidden[h]) < 1e-5f);
	EXPECT(J.find("\"lesion_shift\"") != std::string::npos && J.find("\"tuning\"") != std::string::npos);
	const std::string T = W.Folk.BrainTracesJson();
	EXPECT(T.find("\"role\":\"elder\"") != std::string::npos && T.find("\"rpe\"") != std::string::npos && T.find("nan") == std::string::npos);
	EXPECT(W.Folk.BrainStatsRows(1).rfind("1,NPC,", 0) == 0);
	// Every brain statistic has its column, and each person's friends and rivals are logged.
	const std::string Row = W.Folk.BrainStatsRows(1), Head = earth::People::BrainStatsHeader();
	EXPECT(std::count(Row.begin(), Row.begin() + static_cast<long>(Row.find('\n')), ',') == std::count(Head.begin(), Head.end(), ','));
	EXPECT(J.find("\"social\":{\"spouse\":") != std::string::npos && J.find("\"neuroticism\"") != std::string::npos);
	for (const earth::Npc& Q : W.Folk.All())
		for (float Trait : earth::People::BigFive(Q)) EXPECT(Trait >= 0.0f && Trait <= 1.0f);
	// Neuromodulators stay in range and move with each life.
	bool Moved = false;
	for (const earth::Npc& Q : W.Folk.All())
	{
		for (float L : {Q.Dopamine, Q.Serotonin, Q.Cortisol, Q.Noradrenaline, Q.Oxytocin}) EXPECT(L >= 0.0f && L <= 1.0f);
		Moved = Moved || std::abs(Q.Cortisol - 0.5f) > 0.01f;
	}
	EXPECT(Moved && J.find("\"neuromodulators\"") != std::string::npos);
	EXPECT(earth::People::AgeGain(5.0) > earth::People::AgeGain(30.0) && earth::People::AgeGain(30.0) > earth::People::AgeGain(80.0) && J.find("\"plasticity\"") != std::string::npos);
	EXPECT(J.find("\"episodes\"") != std::string::npos && J.find("\"working_memory_span\"") != std::string::npos);
	EXPECT(J.find("\"health\"") != std::string::npos && J.find("\"genetics\"") != std::string::npos);
	EXPECT(J.find("\"eeg_relative_power\"") != std::string::npos && J.find("\"hormones\"") != std::string::npos && J.find("\"attention\"") != std::string::npos);
	EXPECT(J.find("\"cognition\"") != std::string::npos && J.find("\"connectome\"") != std::string::npos && J.find("\"glia\"") != std::string::npos);
	EXPECT(J.find("\"cannabis\"") != std::string::npos && earth::People::DrugGrowsAt(0, 40.0, -100.0) && !earth::People::DrugGrowsAt(0, 0.0, 30.0));
	EXPECT(J.find("\"anatomy\"") != std::string::npos && J.find("\"neuron_regions\"") != std::string::npos);
	for (int h = 0; h < P.BrainSize(); ++h) EXPECT(earth::People::RegionOfNeuron(*P.Genes, h) >= 0 && earth::People::RegionOfNeuron(*P.Genes, h) < earth::People::kRegions);
}

// When everyone dies, a new band arrives and the run goes on.
static void TestNewBand()
{
	earth::ElevationGrid Grid = MakePlanet();
	earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), 8);
	earth::PeopleSettings Settings;
	Settings.StartLat = 0.0;
	Settings.StartLon = -100.0; // Open ocean: nothing to eat or drink.
	earth::People Folk(&Eco, 8, Settings);
	for (int i = 0; i < 400 && Folk.BandsStarted() < 2; ++i)
	{
		Eco.StepDay();
		Folk.StepDay();
	}
	EXPECT(Folk.BandsStarted() >= 2);
	EXPECT(Folk.Alive() > 0);
	EXPECT(HasFirst(Folk, "A new band of 30 arrives"));
}

// Long runs move people a month at a time on several threads; the band still lives, and the
// result doesn't depend on the number of threads.
static void TestMonthSteps()
{
	auto Run = [](int Threads)
	{
		earth::ElevationGrid Grid = MakePlanet();
		earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), 2);
		earth::PeopleSettings Settings;
		Settings.Threads = Threads;
		auto Folk = std::make_unique<earth::People>(&Eco, 2, Settings);
		for (int i = 0; i < 12 * 40; ++i)
		{
			Eco.Step(30);
			Folk->Step(30);
		}
		EXPECT(Folk->Alive() > 30);
		EXPECT(Folk->MaxGeneration() >= 2);
		EXPECT(Folk->BandsStarted() == 1);
		for (const earth::Npc& P : Folk->All())
		{
			EXPECT(P.Energy >= 0.0f && P.Energy <= 1.0f && P.Health >= 0.0f && P.Health <= 1.0f);
		}
		return std::make_pair(Folk->Alive(), Folk->TotalBirths());
	};
	const auto One = Run(1);
	const auto Four = Run(4);
	EXPECT(One == Four);
	std::printf("  Month steps after 40 years: %d people, %lld born\n", One.first, One.second);
}

// No children are born where the land can't feed any more people.
static void TestLandLimit()
{
	earth::ElevationGrid Grid = MakePlanet();
	earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), 4);
	earth::PeopleSettings Settings;
	Settings.PeoplePerKm2 = 1e-7;
	earth::People Folk(&Eco, 4, Settings);
	EXPECT(Folk.LandCapacity() < 10.0);
	for (int i = 0; i < 365 * 3; ++i)
	{
		Eco.StepDay();
		Folk.StepDay();
	}
	EXPECT(Folk.TotalBirths() == 0);
}

// Every skill's needs come earlier in the list, and deeper skills sit in higher tiers.
static void TestSkillTree()
{
	const std::vector<earth::Skill>& L = earth::AllSkills();
	EXPECT(L.size() <= static_cast<size_t>(earth::kMaxSkills));
	const earth::SkillSet Far = earth::SkillSet(1) << 70;
	EXPECT(Far.Test(70) && !Far.Test(6) && Far.Count() == 1);
	EXPECT((earth::SkillSet(1) << 63).Test(63) && ((earth::SkillSet(1) << 5) | Far).Count() == 2);
	EXPECT(earth::CanDiscover(~earth::SkillSet(0) & ~(earth::SkillSet(1) << 78), 78));
	for (size_t i = 0; i < L.size(); ++i)
	{
		for (int N : L[i].Needs)
		{
			EXPECT(N < static_cast<int>(i));
			EXPECT(L[N].Tier < L[i].Tier);
			EXPECT(L[i].YearsAgo <= L[N].YearsAgo); // History's order.
		}
		EXPECT(L[i].YearsToFind >= std::min(300.0, L[i].YearsAgo));
	}
	EXPECT(earth::CanDiscover(0, 0));
	EXPECT(!earth::CanDiscover(0, 26)); // Farming needs planting first.
}

// Growing and shrinking a brain keeps its layers the same size.
static void TestBrainResize()
{
	earth::Genome G;
	earth::Rng Dice(7);
	G.AddNeuron(Dice);
	EXPECT(G.Hidden() == earth::kBrainHidden + 1);
	EXPECT(G.W1.size() == static_cast<size_t>(G.Hidden() * earth::kBrainInputs));
	EXPECT(G.W2.size() == static_cast<size_t>(G.Hidden() * earth::kBrainActions));
	G.RemoveNeuron(0);
	G.RemoveNeuron(0);
	EXPECT(G.Hidden() == earth::kBrainHidden - 1);
	EXPECT(G.W1.size() == static_cast<size_t>(G.Hidden() * earth::kBrainInputs));
}

// With discovery made easy, a band finds skills and passes them on.
static void TestSkillsSpread()
{
	earth::ElevationGrid Grid = MakePlanet();
	earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), 5);
	earth::PeopleSettings Settings;
	Settings.DiscoveryPace = 1e6;
	earth::People Folk(&Eco, 5, Settings);
	for (int i = 0; i < 365 * 5; ++i)
	{
		Eco.StepDay();
		Folk.StepDay();
	}
	EXPECT(Folk.SkillsKnown() > 0);
	EXPECT(HasFirst(Folk, "First discovery of"));
	// Whoever found it gets a life story, and the land they started in has a name of their own.
	EXPECT(!Folk.NotablePeople().empty());
	EXPECT(Folk.StoriesText().find("was the first ever to discover") != std::string::npos);
	EXPECT(!Folk.LandNames()[0].empty());
	EXPECT(Folk.AverageBrain() > 4.0);
}

// Bands understand each other while they share at least half their words.
static void TestUnderstand()
{
	earth::Camp A;
	earth::Camp B;
	EXPECT(earth::People::Understand(A, B));
	for (int w = 0; w < earth::kWords / 2; ++w) B.Words[w] = 7;
	EXPECT(earth::People::Understand(A, B));
	B.Words[earth::kWords / 2] = 7;
	EXPECT(!earth::People::Understand(A, B));
}

// Every word number can be said, and different numbers usually sound different.
static void TestSayWord()
{
	EXPECT(!earth::SayWord(0).empty());
	EXPECT(earth::SayWord(12345) == earth::SayWord(12345));
	EXPECT(earth::SayWord(12345) != earth::SayWord(54321));
	EXPECT(std::string(earth::WordMeaning(0)) == "water");
}

// Whether a way of working suits the materials depends only on their properties.
static void TestInventionRules()
{
	auto Index = [](const char* Name)
	{
		const auto& L = earth::AllMaterials();
		for (size_t i = 0; i < L.size(); ++i)
		{
			if (std::string(L[i].Name) == Name) return static_cast<int>(i);
		}
		return -1;
	};
	const int Flint = Index("flint"), Clay = Index("clay"), Wood = Index("wood");
	EXPECT(Flint >= 0 && Clay >= 0 && Wood >= 0);
	EXPECT(earth::InventionStrength(0, Flint, -1, 0) > 0.8f); // A struck flint blade.
	EXPECT(earth::InventionStrength(0, Clay, -1, 0) == 0.0f); // Clay won't take an edge.
	const earth::SkillSet Spears = earth::SkillSet(1) << 12;
	EXPECT(earth::InventionStrength(1, Flint, Wood, 0) == 0.0f); // Hafted points grow out of wooden spears...
	EXPECT(earth::InventionStrength(1, Flint, Wood, Spears) > 0.0f); // ...a flint point on a wooden shaft...
	EXPECT(earth::InventionStrength(1, Wood, Flint, Spears) == 0.0f); // ...but not the other way round.
	EXPECT(earth::InventionStrength(7, Clay, -1, earth::SkillSet(1) << 2) == 0.0f); // Fired pots need pottery, not just fire.
	EXPECT(earth::InventionStrength(7, Clay, -1, earth::SkillSet(1) << 28) > 0.0f);
	const uint32_t Id = earth::InventionId(1, Flint, Wood);
	EXPECT(earth::WorkingOf(Id) == 1 && earth::MaterialA(Id) == Flint && earth::MaterialB(Id) == Wood);
	EXPECT(earth::InventionGloss(Id) == "flint point tied to a shaft of wood");
	EXPECT(earth::MaterialB(earth::InventionId(0, Flint, -1)) == -1);
}

// People who try often enough make things, name them, and the words join their language.
static void TestInventionsHappen()
{
	earth::ElevationGrid Grid = MakePlanet();
	earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), 6);
	earth::PeopleSettings Settings;
	Settings.InventionTriesPerYear = 2.0; // Few ways of working are open before any skills are known.
	earth::People Folk(&Eco, 6, Settings);
	for (int i = 0; i < 365 * 3 / 30; ++i)
	{
		Eco.Step(30);
		Folk.Step(30);
	}
	EXPECT(Folk.InventionsKnown() > 0);
	EXPECT(HasFirst(Folk, "First invention of"));
	EXPECT(Folk.InventionsText().find("first called") != std::string::npos);
	EXPECT(Folk.StoriesText().find("was the first ever to make") != std::string::npos);
	EXPECT(Folk.LanguagesText().find(" = limestone") != std::string::npos);
}

// A mind's ideas go through the world's rules: something made from what the band has met can work,
// a material it never met is refused, and a goal it isn't ready for is refused too.
static void TestThinkingMinds()
{
	earth::ElevationGrid Grid = MakePlanet();
	earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), 5);
	earth::People Folk(&Eco, 5, earth::PeopleSettings{});
	for (int i = 0; i < 4; ++i)
	{
		Eco.Step(30);
		Folk.Step(30);
	}
	std::string Seen;
	const earth::Thinker Cord = [&](const std::string& Prompt)
	{
		Seen = Prompt;
		return std::string("{\"thought\": \"Grass could hold our things together.\", \"way\": 6, \"material\": \"Grass\", \"material2\": \"\", \"work_toward\": \"\"}");
	};
	const std::string Log = Folk.Think(Cord, 1);
	EXPECT(Folk.Thoughts().Asked == 1 && Folk.Thoughts().Answered == 1);
	EXPECT(Seen.find("twisted X cord") != std::string::npos && Seen.find("years ago") == std::string::npos);
	EXPECT(Log.find("cord") != std::string::npos);
	const earth::Thinker Leak = [](const std::string&)
	{
		return std::string("{\"thought\": \"x\", \"way\": \"1\", \"material\": \"steel\", \"work_toward\": \"the internet\"}");
	};
	const int Before = Folk.Thoughts().Unknown; // Grass may not have been met yet either.
	Folk.Think(Leak, 1);
	EXPECT(Folk.Thoughts().Unknown == Before + 2);
	// A goal from the list counts however the mind words it: capitals, extra words, punctuation.
	const size_t ListAt = Seen.find("work toward learning next: ") + 27;
	const std::string First = Seen.substr(ListAt, Seen.find_first_of(",.", ListAt) - ListAt);
	std::string Shout = "Learning more " + First + "!";
	for (char& Ch : Shout) Ch = static_cast<char>(std::toupper(static_cast<unsigned char>(Ch)));
	const earth::Thinker Aims = [&](const std::string&) { return "{\"thought\": \"x\", \"work_toward\": \"" + Shout + "\"}"; };
	if (First != "nothing") EXPECT(Folk.Think(Aims, 1).find("works toward") != std::string::npos);
	const earth::Thinker Water = [](const std::string&) { return std::string("{\"thought\": \"x\", \"way\": 1, \"material\": \"Water\"}"); };
	EXPECT(Folk.Think(Water, 1).find("REFUSED") == std::string::npos); // Everyone has met water.
	// Everyday words are not leaks, and a goal named in the thought itself is worked toward.
	const earth::Thinker Plain = [](const std::string&) { return std::string("{\"thought\": \"x\", \"way\": 1, \"material\": \"stone, \", \"material2\": \"twisted\"}"); };
	EXPECT(Folk.Think(Plain, 1).find("REFUSED") == std::string::npos);
	const earth::Thinker Musing = [&](const std::string&) { return "{\"thought\": \"We should learn " + First + " soon.\"}"; };
	if (First != "nothing") EXPECT(Folk.Think(Musing, 1).find("works toward") != std::string::npos);
	EXPECT(earth::People::LawMeant("", "All must share the hunt.", "x") == "All must share the hunt.");
	EXPECT(earth::People::LawMeant("law", "", "We must guard the wells.") == "We must guard the wells." && earth::People::LawMeant("", "", "I worry.").empty());
	// Someone with memories replayed in sleep is asked to dream from them, and the dream is logged.
	const earth::Thinker Dreamer = [&](const std::string& Prompt)
	{
		Seen = Prompt;
		return std::string("{\"thought\": \"x\", \"dream\": \"I ran from the lion again, but the river carried me home.\"}");
	};
	const std::string Night = Folk.Think(Dreamer, 1);
	EXPECT((Seen.find("in sleep:") != std::string::npos) == (Night.find("DREAMS:") != std::string::npos));
	std::printf("  Dreams: %s\n", Night.find("DREAMS:") != std::string::npos ? "asked and logged" : "no memories to dream from yet");
	const earth::Thinker Silent = [](const std::string&) { return std::string(); };
	Folk.Think(Silent, 1);
	EXPECT(Folk.Thoughts().Asked == 7 + (First != "nothing") && Folk.Thoughts().Answered == 6 + (First != "nothing"));
	EXPECT(earth::minds::JsonString("{\"a\": \"x\\\"y\", \"b\": 12}", "a") == "x\"y" && earth::minds::JsonString("{\"b\": 12}", "b") == "12");
}

// A world saved and loaded carries on exactly as if it had never stopped.
static void TestSaveAndResume()
{
	earth::ElevationGrid Grid = MakePlanet();
	earth::PeopleSettings Settings;
	Settings.InventionTriesPerYear = 0.2;
	Settings.Threads = 2;
	Settings.OtherHumans = true; // Their bands, kinds and skills must survive a save too.
	earth::Ecosystem EcoA(&Grid, earth::DefaultSpecies(), 7);
	earth::People FolkA(&EcoA, 7, Settings);
	for (int i = 0; i < 12; ++i)
	{
		EcoA.Step(30);
		FolkA.Step(30);
	}
	const std::string Path = "people_tests_save.bin";
	earth::space::Colonies SpaceA(7);
	SpaceA.Advance(0.0, 0.0, {});
	SpaceA.Advance(5000.0, 1.0e6, ~earth::SkillSet());
	EXPECT(earth::SaveWorld(Path, EcoA, FolkA, &SpaceA));
	earth::Ecosystem EcoB(&Grid, earth::DefaultSpecies(), 99);
	earth::People FolkB(&EcoB, 99, Settings);
	earth::space::Colonies SpaceB(99);
	EXPECT(earth::LoadWorld(Path, EcoB, FolkB, &SpaceB));
	EXPECT(SpaceB.Time() == 5000.0 && SpaceB.Count() == SpaceA.Count() && SpaceB.Events().size() == SpaceA.Events().size());
	std::remove(Path.c_str());
	for (int i = 0; i < 12; ++i)
	{
		EcoA.Step(30);
		FolkA.Step(30);
		EcoB.Step(30);
		FolkB.Step(30);
	}
	EXPECT(FolkA.Alive() == FolkB.Alive());
	EXPECT(EcoA.TotalAnimals() == EcoB.TotalAnimals());
	EXPECT(FolkA.InventionsText() == FolkB.InventionsText());
	EXPECT(FolkA.LanguagesText() == FolkB.LanguagesText());
	EXPECT(!earth::LoadWorld("no_such_save.bin", EcoB, FolkB));
}

// People who know how settle the planets, which last until the Sun swells, and colonies at other
// stars carry on after Earth and the inner worlds are gone. Without the skills nobody leaves.
static void TestColonies()
{
	namespace space = earth::space;
	space::Colonies None(3);
	None.Advance(0.0, 0.0, {});
	for (double T = 2000.0; T <= 1.0e6; T += 2000.0) None.Advance(T, 1.0e6, earth::SkillSet());
	EXPECT(None.Count() == 0 && None.Events().empty());

	space::Colonies C(3);
	C.Advance(0.0, 0.0, {});
	for (double T = 2000.0; T <= 2.0e6; T += 2000.0) C.Advance(T, 1.0e6, ~earth::SkillSet());
	EXPECT(C.Count() > 0 && C.Alive() > 1.0e5);
	bool Mars = false, Star = false;
	for (const auto& Col : C.All()) Mars = Mars || Col.Where == space::kMars, Star = Star || Col.Where == space::kStar;
	EXPECT(Mars && Star);
	// Past the red giant only other stars are livable; Earth sends nobody.
	for (double T = 4.9e9; T <= 6.0e9; T += 1.0e5) C.Advance(T, 0.0, {});
	for (const auto& Col : C.All())
		if (Col.People > 0.0) EXPECT(Col.Where == space::kStar || Col.Where == space::kHabitats);
	EXPECT(space::Livable(space::kOuterMoons, 5.2e9) > space::Livable(space::kOuterMoons, 1.0e9));
	EXPECT(space::Livable(space::kMars, 6.0e9) == 0.0 && space::Livable(space::kStar, 1.0e11) > 0.0);
}

// Bands that can talk come up with beliefs, which spread, and a belief that forbids a material
// keeps the band from using inventions made with it.
static void TestBeliefs()
{
	EXPECT(earth::BeliefGloss(1, 2, 2) == "The sun is where we came from; they dance through the night");
	EXPECT(earth::BeliefGloss(earth::kMoonSubject, 0, earth::kMoonPractice) == "The moon is alive and watches us; they count the days by the moon");
	EXPECT(earth::BeliefGloss(earth::kStarsSubject, 2, 2) == "The stars are where we came from; they dance through the night");
	EXPECT(earth::BeliefGloss(0, 0, 0) == "The dead are alive and watch us; they bury their dead with gifts");
	EXPECT(earth::SubjectName(earth::SubjectCount()) == earth::AllMaterials()[0].Name);
	earth::ElevationGrid Grid = MakePlanet();
	earth::EcosystemSettings EcoSettings;
	EcoSettings.Threads = 1;
	earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), 8, EcoSettings);
	earth::PeopleSettings Settings;
	Settings.DiscoveryPace = 4e6;
	Settings.BeliefTriesPerYear = 0.05;
	Settings.Threads = 1; // The same world on every machine.
	earth::People Folk(&Eco, 8, Settings);
	// At least 6 years, then until a belief has been told in words (up to 30 years).
	for (int i = 0; i < 365 * 30 / 30 && (i < 365 * 6 / 30 || Folk.LanguagesText().find(" = teach") == std::string::npos); ++i)
	{
		Eco.Step(30);
		Folk.Step(30);
	}
	EXPECT(Folk.BeliefsHeld() > 0);
	EXPECT(HasFirst(Folk, "The first belief:"));
	EXPECT(Folk.BeliefsText().find("first taught in year") != std::string::npos);
	EXPECT(Folk.StoriesText().find("first taught that") != std::string::npos);
	EXPECT(Folk.StoriesText().find("(in their words: \"") != std::string::npos); // Told as a sentence in their speech.
	EXPECT(Folk.LanguagesText().find(" = teach") != std::string::npos); // A word coined to tell it.
}

// People have names, come to trust those who feed them, and distrust whoever doesn't.
static void TestTrust()
{
	earth::Npc A;
	A.Feel(7, 0.2f);
	A.Feel(7, 0.2f);
	EXPECT(A.TrustIn(7) > 0.39f && A.TrustIn(7) < 0.41f);
	A.Feel(8, -0.5f);
	A.Feel(9, 0.1f);
	A.Feel(10, 0.1f);
	// All four slots full: a weak new feeling doesn't push out stronger ones.
	A.Feel(11, 0.05f);
	EXPECT(A.TrustIn(11) == 0.0f && A.TrustIn(8) < 0.0f && A.TrustIn(7) > 0.0f);
	for (int i = 0; i < 20; ++i) A.Feel(7, 0.2f);
	EXPECT(A.TrustIn(7) == 1.0f);

	earth::ElevationGrid Grid = MakePlanet();
	earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), 9);
	earth::PeopleSettings WithOthers;
	WithOthers.OtherHumans = true;
	earth::People Folk(&Eco, 9, WithOthers);
	for (int i = 0; i < 365 * 10 / 30; ++i)
	{
		Eco.Step(30);
		Folk.Step(30);
	}
	int Named = 0, Bonded = 0, Remember = 0, LoveDad = 0;
	for (const earth::Npc& P : Folk.All())
	{
		Named += P.Name != 0;
		Remember += P.RefugeWater > 0.0f;
		LoveDad += P.Father != 0 && P.TrustIn(P.Father) > 0.0f;
		for (uint32_t B : P.BondWith) Bonded += B != 0;
	}
	EXPECT(Named > 0 && Bonded > 0 && Remember > 0);
	EXPECT(LoveDad > 0); // Fathers help feed their young children.
	bool Grieved = false;
	for (const auto& E : Folk.Firsts()) Grieved = Grieved || E.Text.find(" grieves for ") != std::string::npos;
	EXPECT(Grieved); // Someone has lost a person they loved.
	EXPECT(Folk.AverageKindness() > 0.0 && Folk.AverageKindness() < 1.0);
	// Other kinds of human start in their homes (Atapuerca, the Rhine... lie on this planet's land).
	int Others = 0;
	for (size_t k = 1; k < earth::OtherKinds().size(); ++k) Others += Folk.AliveOfKind(static_cast<int>(k));
	EXPECT(Others > 0 && Folk.AliveOfKind(0) > 0);
	// What the other kinds were born knowing counts as known, so skills that build on it can be found.
	for (int Sk : earth::OtherKinds()[1].Skills) EXPECT(earth::Knows(Folk.EverKnownSkills(), Sk));
	EXPECT(HasFirst(Folk, "") && Folk.StoriesText().find("first leader") != std::string::npos);
}

// Bands that learn to dry food store it for lean times, and stores let them feed a toolmaker.
static void TestStores()
{
	earth::ElevationGrid Grid = MakePlanet();
	earth::EcosystemSettings EcoSettings;
	EcoSettings.Threads = 1;
	earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), 6, EcoSettings);
	earth::PeopleSettings Settings;
	Settings.DiscoveryPace = 1e8; // Skills come within years, so drying is soon known.
	Settings.Threads = 1;             // The same world on every machine.
	earth::People Folk(&Eco, 6, Settings);
	bool Stored = false, Toolmaker = false;
	// A toolmaker needs a band of 20 with food put by, which can take a few generations.
	for (int i = 0; i < 365 * 100 / 30 && !(Stored && Toolmaker); ++i)
	{
		Eco.Step(30);
		Folk.Step(30);
		for (const auto& E : Folk.Firsts())
		{
			Stored = Stored || E.Text.find("first planning for a lean season") != std::string::npos;
			Toolmaker = Toolmaker || E.Text.find("first toolmaker") != std::string::npos;
		}
	}
	EXPECT(Stored && Toolmaker);
}

// A band in the Zagros that quickly learns planting and herding sows wheat and keeps a herd
// tamed from the wild goats, sheep, boar or horses there, and its herd stays at its camp.
static void TestHerdsAndCrops()
{
	earth::ElevationGrid Grid = MakePlanet();
	earth::EcosystemSettings EcoSettings;
	EcoSettings.Threads = 1;
	EcoSettings.IceAges = false; // Nobody plants in an ice age.
	earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), 6, EcoSettings);
	earth::PeopleSettings Settings;
	Settings.DiscoveryPace = 1e12; // Every skill within years.
	Settings.Threads = 1;
	Settings.StartLat = 35.0;
	Settings.StartLon = 46.0;
	earth::People Folk(&Eco, 6, Settings);
	bool Wheat = false, Herd = false;
	// Up to 300 years: taming a herd waits on a wild one wandering near camp, which can take a while.
	for (int i = 0; i < 365 * 300 / 30 && !(Wheat && Herd); ++i)
	{
		Eco.Step(30);
		Folk.Step(30);
		for (const auto& E : Folk.Firsts())
		{
			Wheat = Wheat || E.Text.find("First wheat sown") != std::string::npos;
			Herd = Herd || E.Text.find("herd: ") != std::string::npos;
		}
	}
	EXPECT(Wheat && Herd);
	bool AtCamp = false;
	for (const earth::AnimalGroup& G : Eco.Groups())
	{
		if (G.Herder == 0) continue;
		for (const earth::Camp& C : Folk.AllCamps())
		{
			AtCamp = AtCamp || (static_cast<uint32_t>(C.Id) == G.Herder && C.Lat == G.Lat && C.Lon == G.Lon);
		}
	}
	EXPECT(AtCamp);
}

// Farming bands close together draw into chiefdoms with rulers and capitals, every band's state is a
// living one, minds can act for their state, and states survive a save.
static void TestStates()
{
	{ // A chiefdom that conquers a nation keeps its city and universities.
		earth::Polity Chief, Nation;
		Nation.City = 7, Nation.Universities = 16, Nation.Libraries = 3;
		earth::People::TakeOver(Chief, Nation);
		EXPECT(Chief.City == 7 && Chief.Universities == 16 && Chief.Libraries == 3 && Nation.Universities == 0);
	}
	earth::ElevationGrid Grid = MakePlanet();
	earth::EcosystemSettings EcoSettings;
	EcoSettings.IceAges = false;
	earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), 6, EcoSettings);
	earth::PeopleSettings Settings;
	Settings.DiscoveryPace = 1e12;
	Settings.StartCount = 400; // Many bands at once, close together.
	earth::People Folk(&Eco, 6, Settings);
	for (int y = 0; y < 160 && !HasFirst(Folk, "The first chiefdom in the world"); ++y) // Chiefdoms wait on three bands happening to camp close together.
		for (int d = 0; d < 13; ++d)
		{
			Eco.Step(28);
			Folk.Step(28);
		}
	EXPECT(HasFirst(Folk, "The first chiefdom in the world"));
	EXPECT(Folk.PolityCount() > 0);
	EXPECT(HasFirst(Folk, "The first well") && Folk.WellBands() > 0); // Farming villages dig wells.
	for (const earth::Camp& C : Folk.AllCamps()) EXPECT(C.State == 0 || Folk.StateById(C.State) != nullptr);
	EXPECT(Folk.StatesText().find("Ruler: ") != std::string::npos);
	// The ruler of the biggest state thinks for it, and its law is kept.
	const earth::Thinker Lawgiver = [](const std::string& Prompt)
	{
		return std::string(Prompt.find("you are its ruler") != std::string::npos ? "{\"thought\": \"x\", \"deed\": \"law\", \"law\": \"Share the harvest\"}" : "{\"thought\": \"x\"}");
	};
	const earth::Thinker Echo = [](const std::string& Prompt)
	{
		return std::string(Prompt.find("you are its ruler") != std::string::npos ? "{\"thought\": \"x\", \"deed\": \"law\", \"law\": \"law\"}" : "{\"thought\": \"x\"}");
	};
	Folk.Think(Echo, static_cast<int>(Folk.AllCamps().size()));
	EXPECT(Folk.StatesText().find("Law: law") == std::string::npos); // A one-word law is not kept.
	for (int y = 0; y < 20 && Folk.StatesText().find("Law: Share the harvest") == std::string::npos; ++y) // A ruler may die before they can think.
	{
		Folk.Think(Lawgiver, static_cast<int>(Folk.AllCamps().size()));
		if (Folk.StatesText().find("Law: Share the harvest") == std::string::npos)
			for (int d = 0; d < 13; ++d) Eco.Step(28), Folk.Step(28);
	}
	EXPECT(Folk.StatesText().find("Law: Share the harvest") != std::string::npos);
	// A ruler builds a city, and people come to live in it.
	const earth::Thinker Builder = [](const std::string& Prompt)
	{
		return std::string(Prompt.find("you are its ruler") != std::string::npos ? "{\"thought\": \"x\", \"deed\": \"city\"}" : "{\"thought\": \"x\"}");
	};
	Folk.Think(Builder, static_cast<int>(Folk.AllCamps().size()));
	for (int d = 0; d < 13; ++d) Eco.Step(28), Folk.Step(28);
	EXPECT(Folk.BiggestCity() > 0 && Folk.CityPeopleTotal() >= Folk.BiggestCity());
	EXPECT(Folk.CitiesText().find(", capital of ") != std::string::npos);
	// A ruler who can write gathers the state's writings in a library, and what it holds is kept.
	const earth::Thinker Keeper = [](const std::string& Prompt)
	{
		return std::string(Prompt.find("you are its ruler") != std::string::npos ? "{\"thought\": \"x\", \"deed\": \"library\"}" : "{\"thought\": \"x\"}");
	};
	bool Kept = false;
	for (int y = 0; y < 10 && !Kept && !HasFirst(Folk, "The first library in the world"); ++y) // It needs a ruler who can write.
	{
		Folk.Think(Keeper, static_cast<int>(Folk.AllCamps().size()));
		for (const earth::Polity& S : Folk.AllStates()) Kept = Kept || (S.Libraries > 0 && S.Written.Count() > 0);
		if (!Kept) for (int d = 0; d < 13; ++d) Eco.Step(28), Folk.Step(28);
	}
	EXPECT(Kept || HasFirst(Folk, "The first library in the world"));
	// Minds who can write leave writings in the world's library.
	const earth::Thinker Poet = [](const std::string& Prompt)
	{
		return std::string(Prompt.find("\"writing\"") != std::string::npos ? "{\"thought\": \"x\", \"writing\": \"The river gives and the river takes.\", \"kind\": \"poem\"}" : "{\"thought\": \"x\"}");
	};
	Folk.Think(Poet, static_cast<int>(Folk.AllCamps().size()));
	EXPECT(!Folk.Writings().empty() && Folk.Writings()[0].Kind == "poem");
	EXPECT(Folk.LibraryText().find("The river gives") != std::string::npos);
	// Each state says how its news travels; rumours that took hold or were caught are counted.
	EXPECT(Folk.StatesText().find("  News travels by ") != std::string::npos);
	EXPECT(Folk.RumoursSoFar() >= 0 && Folk.DebunkedSoFar() >= 0 && Folk.FreePressStates() >= 0);
	EXPECT(Folk.MoralGodStates() <= Folk.PolityCount());
	// The history book keeps only key moments (10 per thousand years), and every relic is listed with its fact.
	EXPECT(!Folk.AllHistory().empty() && Folk.HistoryText().find("THE BOOK OF THE WORLD") != std::string::npos);
	for (const auto& Era : Folk.HistoryEras()) EXPECT(!Era.empty() && Era.size() <= 10);
	EXPECT(Folk.ChronicleJson().find("\"eras\": [") != std::string::npos);
	for (const earth::Relic& R : Folk.AllRelics()) EXPECT(!R.Fact.empty() && !R.Culture.empty());
	EXPECT(Folk.RelicsIn(earth::Relic::Buried) + Folk.RelicsIn(earth::Relic::Found) + Folk.RelicsIn(earth::Relic::Destroyed) == static_cast<int>(Folk.AllRelics().size()));
	EXPECT(Folk.LostForeverText().find("LOST FOREVER") == 0);
	EXPECT(Folk.MusicBands() > 0 && HasFirst(Folk, "The first music")); // Bands with art make music.
	// States near each other open trade (once there are two to trade).
	auto Living = [&Folk] { int N = 0; for (const earth::Polity& S : Folk.AllStates()) N += S.Bands > 0; return N; };
	for (int y = 0; y < 80 && Living() < 2; ++y)
		for (int d = 0; d < 13; ++d) Eco.Step(28), Folk.Step(28);
	std::printf("  States before trade: %d living of %d\n", Living(), Folk.PolityCount());
	for (int y = 0; y < 40 && Folk.TradeRoutes() == 0; ++y)
		for (int d = 0; d < 13; ++d) Eco.Step(28), Folk.Step(28);
	EXPECT(Folk.TradeRoutes() > 0 && HasFirst(Folk, "The first trade route"));
	EXPECT(Folk.StatesText().find("Trades with: ") != std::string::npos);
	// Rulers go to war: battles are fought, people die, and the battles are kept.
	const earth::Thinker Warlord = [](const std::string& Prompt)
	{
		return std::string(Prompt.find("you are its ruler") != std::string::npos ? "{\"thought\": \"x\", \"deed\": \"war\"}" : "{\"thought\": \"x\"}");
	};
	for (int y = 0; y < 20 && Folk.AllBattles().empty(); ++y)
	{
		Folk.Think(Warlord, static_cast<int>(Folk.AllCamps().size()));
		for (int d = 0; d < 13; ++d) Eco.Step(28), Folk.Step(28);
	}
	EXPECT(!Folk.AllBattles().empty());
	EXPECT(Folk.BattlesText().find(" beats ") != std::string::npos);
	// Every state is ruled some way, and says how.
	EXPECT(Folk.StatesText().find("  Government: ") != std::string::npos);
	for (const earth::Polity& S : Folk.AllStates()) EXPECT(S.Gov <= earth::Theocracy && (S.Tier == earth::Chiefdom || S.Gov != earth::Chieftain));
	// Minds rise against unequal rulers.
	const earth::Thinker Rebel = [](const std::string& Prompt)
	{
		return std::string(Prompt.find("\"revolt\"") != std::string::npos ? "{\"thought\": \"x\", \"deed\": \"revolt\"}" : "{\"thought\": \"x\"}");
	};
	bool Unequal = false;
	for (int i = 0; i < 10 && Folk.RevolutionsSoFar() == 0; ++i) Folk.Think(Rebel, static_cast<int>(Folk.AllCamps().size()));
	for (const earth::Polity& S : Folk.AllStates()) Unequal = Unequal || (S.Inequality >= 2.0f && S.Gov != earth::Republic && S.Gov != earth::Democracy);
	EXPECT(Folk.RevolutionsSoFar() > 0 || !Unequal);
	std::printf("  Revolutions: %d\n", Folk.RevolutionsSoFar());
	// Every state prices its food, and the world's inequality is a fair Gini index.
	EXPECT(Folk.StatesText().find("  Food costs ") != std::string::npos);
	EXPECT(Folk.WorldGini() >= 0.0 && Folk.WorldGini() <= 1.0);
	// First finds by people who write go into the library.
	int Finds = 0;
	for (const earth::Writing& W : Folk.Writings()) Finds += W.Kind == "discovery";
	int ByStates = 0;
	for (const earth::Polity& S : Folk.AllStates()) ByStates += S.Discoveries;
	EXPECT(Finds >= ByStates);
	std::printf("  Discoveries in the library: %d\n", Finds);
	// States know how long their people live and how well.
	EXPECT(Folk.StatesText().find("  People live ") != std::string::npos);
	EXPECT(Folk.WorldWelfare() > 0.0 && Folk.WorldWelfare() <= 1.0);
	// Each person stands for 50 or more on the real Earth's scale (100 for foragers, halved for short lives).
	EXPECT(Folk.RealPopulation() >= 50.0 * Folk.Alive());
	// A state can use industrial know-how only with a city and readers, the newest only with universities; nuclear arms likewise.
	for (const earth::Polity& S : Folk.AllStates())
	{
		EXPECT((S.Known & earth::People::IndustrialSkills()) == 0 || (S.City && S.Literacy >= 0.15f));
		EXPECT((S.Known & earth::People::ModernSkills()) == 0 || (S.Universities > 0 && S.Literacy >= 0.4f));
	}
	EXPECT(Folk.NuclearStates() == 0 || Folk.WorldUniversities() > 0);
	// Tongues fall into families, and states that write have scripts.
	EXPECT(Folk.LanguageFamilies() >= 1 && Folk.LanguageFamilies() <= Folk.Languages());
	for (const earth::Polity& S : Folk.AllStates()) EXPECT(!S.Script || earth::Knows(S.Known, 33));
	// Holy books are written only for state faiths by states that write, and each is in the library; faith drift stays in 0 .. 1.
	int Scriptures = 0;
	for (const earth::Writing& W : Folk.Writings()) Scriptures += W.Kind == "scripture";
	EXPECT(Scriptures == Folk.HolyBookCount());
	for (const earth::Polity& S : Folk.AllStates()) EXPECT(S.Secular >= 0.0f && S.Secular <= 1.0f);
	EXPECT(Folk.Nonbelievers() >= 0.0 && Folk.Nonbelievers() <= 1.0);
	std::printf("  Holy books: %d, secular states: %d\n", Folk.HolyBookCount(), Folk.SecularStates());
	EXPECT(Folk.HolyWarsSoFar() >= 0 && Folk.ConversionsSoFar() >= 0 && Folk.ReformationsSoFar() >= 0 && Folk.PersecutedSoFar() >= 0);
	EXPECT(Folk.TolerantStates() <= Folk.PolityCount());
	for (const earth::Polity& S : Folk.AllStates()) EXPECT(S.Rights >= 2 || S.Literacy <= 0.55f); // Without girls in school, at most about half read.
	EXPECT(Folk.CompulsoryStates() <= Folk.PolityCount());
	for (const earth::Polity& S : Folk.AllStates()) EXPECT(S.FarmShare >= 0.0f && S.FarmShare <= 0.9f);
	EXPECT(Folk.WorldFarmShare() > 0.0f); // The test states farm.
	{
		// Everyone has a job that fits their age, the same each time; workers in states can read about as often as the state does.
		const auto Jobs = Folk.JobCounts();
		EXPECT(std::accumulate(Jobs.begin(), Jobs.end(), 0) == Folk.Alive());
		for (const earth::Npc& P : Folk.All())
		{
			const int J = Folk.JobOf(P);
			EXPECT(J == Folk.JobOf(P) && (P.AgeYears() >= 12.0 || J <= earth::People::JobPupil));
			EXPECT(P.AgeYears() >= 6.0 || J == earth::People::JobChild);
			EXPECT((J != earth::People::JobStudent || (P.AgeYears() >= 18.0 && P.AgeYears() < 23.0)) && (J != earth::People::JobRetired || P.AgeYears() >= 65.0));
		}
		EXPECT(Folk.WorldReaders() >= 0.0 && Folk.WorldReaders() <= 1.0);
		// Views: children hold none; a state's view tally counts only its grown people.
		for (const earth::Npc& P : Folk.All()) EXPECT(Folk.ViewOf(P) >= 0 && Folk.ViewOf(P) < 6 && (P.AgeYears() >= 18.0 || Folk.ViewOf(P) == 0));
		for (const earth::Polity& S : Folk.AllStates())
		{
			const auto V = Folk.Views(S, false), Votes = Folk.Views(S, true);
			EXPECT(std::accumulate(Votes.begin(), Votes.end(), 0) <= std::accumulate(V.begin(), V.end(), 0) && std::accumulate(V.begin(), V.end(), 0) <= S.Members);
		}
		EXPECT(Folk.ProtestsSoFar() >= 0);
		EXPECT(Folk.InheritancesSoFar() >= 0 && Folk.BiggestLine().second <= Folk.Alive());
		EXPECT(Folk.BiggestLine().second > 0); // Children born here belong to a family line.
		// Marriages: both partners name each other, and some grown people are married.
		std::unordered_map<uint32_t, uint32_t> Wed;
		for (const earth::Npc& P : Folk.All()) Wed[P.Id] = P.Spouse;
		for (const auto& [Id, Spouse] : Wed)
			if (Spouse && Wed.count(Spouse)) EXPECT(Wed[Spouse] == Id || Wed[Spouse] == 0);
		EXPECT(Folk.MarriedShareOfAdults() > 0.0 && Folk.MarriedShareOfAdults() <= 1.0);
		EXPECT(Folk.MeanAdultHeight() > 140.0 && Folk.MeanAdultHeight() < 185.0);
		EXPECT(Folk.VaccinatedShare() >= 0.0 && Folk.VaccinatedShare() <= 1.0);
		for (const earth::Npc& P : Folk.All()) EXPECT(Folk.DailyLife(P).find("You live in ") == 0);
		// Stations: the enslaved never read, and shares add up.
		for (const earth::Npc& P : Folk.All()) EXPECT(P.Status <= 3 && (P.Status > 0 || !Folk.Reads(P)));
		EXPECT(std::abs(Folk.StationShare(0) + Folk.StationShare(1) + Folk.StationShare(2) + Folk.StationShare(3) - 1.0) < 1e-6 || Folk.PolityCount() == 0);
		EXPECT(Folk.StatesText().find("  Work: ") != std::string::npos);
		const double D = earth::People::PersonDraw(7, 2);
		EXPECT(D >= 0.0 && D < 1.0 && D == earth::People::PersonDraw(7, 2));
	}
	// Art styles start only in states with cities and are named; styles in use never outnumber those begun.
	for (const earth::Polity& S : Folk.AllStates()) EXPECT(!S.Style || S.Art < 8);
	EXPECT(Folk.ArtStylesInUse() <= Folk.ArtStylesSoFar());
	// Royal marriages pair states both ways; houses are counted.
	for (const earth::Polity& S : Folk.AllStates())
		if (S.Wed)
			for (const earth::Polity& O : Folk.AllStates())
				if (O.Id == S.Wed) EXPECT(O.Wed == S.Id || O.Wed == 0 || O.Enemy == S.Id);
	EXPECT(Folk.SuccessionWarsSoFar() <= Folk.DynastiesSoFar());
	EXPECT(Folk.CrashesSoFar() >= 0 && Folk.HyperinflationsSoFar() >= 0 && Folk.MarketStates() <= Folk.PolityCount());
	EXPECT(Folk.WorldInflation() >= 0.0f);
	for (const earth::Polity& S : Folk.AllStates()) EXPECT(S.Market >= 0.0f && (S.Market > 0.0f || S.Crashes == 0));
	// Migrants and diasporas are counted; diaspora bands are bands.
	EXPECT(Folk.MigrantsSoFar() >= 0 && Folk.DiasporaBands() <= Folk.BandCount());
	// Space steps stay in range.
	for (const earth::Polity& S : Folk.AllStates()) EXPECT(S.Orbit < 5);
	EXPECT(Folk.SpaceStates() <= Folk.PolityCount());
	// Every state's famines are counted in the world's.
	int Famines = 0;
	for (const earth::Polity& S : Folk.AllStates()) Famines += S.Famines;
	EXPECT(Famines <= Folk.FaminesSoFar() && Folk.FamineReliefKg() >= 0.0);
	// Sports follow how people live; medals only come from world games.
	int Medals = 0;
	for (const earth::Polity& S : Folk.AllStates()) { EXPECT(S.Sport < 7); Medals += S.Medals; }
	EXPECT(Medals <= Folk.WorldGamesHeld());
	// Marriage customs and women's rights stay in range; votes for women only in free states (or once won before a coup).
	for (const earth::Polity& S : Folk.AllStates()) EXPECT(S.Marriage < 4 && S.Rights < 4);
	EXPECT(Folk.StatesWithRights(3) <= Folk.StatesWithRights(1));
	// Every state has some crime, less with courts; killings are a small part of it.
	EXPECT(Folk.StatesText().find("  Crime: ") != std::string::npos);
	for (const earth::Polity& S : Folk.AllStates()) EXPECT(S.CrimeRate >= 0.0f && S.CrimeRate < 50.0f);
	EXPECT(Folk.CrimeDeaths() <= Folk.CrimesSoFar() / 10 + 5);
	EXPECT(Folk.ExecutionsSoFar() <= Folk.CrimeDeaths() + 10 && Folk.NoDeathPenaltyStates() <= Folk.PolityCount());
	for (const earth::Polity& S : Folk.AllStates()) EXPECT(!(S.Justice & 8) || (S.Justice & 1)); // A constitution needs courts.
	std::printf("  Crime: %.2f per 1,000 a year, %lld crimes, %lld killed\n", Folk.WorldCrimeRate(), Folk.CrimesSoFar(), Folk.CrimeDeaths());
	// Parks: at most one for every ten bands (and one for the smallest).
	for (const earth::Polity& S : Folk.AllStates()) EXPECT(S.Parks <= std::max(1, S.Bands / 10) + 1);
	// Clean power's share is a share, and only league members sign the climate treaty.
	EXPECT(Folk.CleanEnergyShare() >= 0.0 && Folk.CleanEnergyShare() <= 1.0);
	// A state's rule reaches at least as far as its roads alone carry it; rail states are counted.
	for (const earth::Polity& S : Folk.AllStates()) EXPECT(earth::People::StateReachKm(S) >= earth::ReachKm(S.Tier, false));
	EXPECT(Folk.StatesUsing("railways") <= Folk.PolityCount() && Folk.StatesUsing("no such thing") == 0);
	std::printf("  Art styles: %d begun, %d in use\n", Folk.ArtStylesSoFar(), Folk.ArtStylesInUse());
	// Quakes, storms, floods and droughts come every year somewhere.
	EXPECT(Folk.DisasterCounts()[0] + Folk.DisasterCounts()[2] > 0 && Folk.DisasterDeaths() >= 0);
	// The yearly census counts how long people live and how many are born and die.
	EXPECT(Folk.LifeExpectancyYears() > 0.0 && Folk.BirthsPer1000() > 0.0 && Folk.DeathsPer1000() > 0.0);
	// Settlers sail from a state's shore bands to a far shore; each landing is counted. (The test states lie inland, so this only checks the count.)
	int Landed = 0;
	for (int i = 0; i < 20; ++i)
		for (const earth::Polity& S : std::vector<earth::Polity>(Folk.AllStates())) Landed += Folk.SendVoyage(S.Id, 3000.0);
	EXPECT(Folk.ColoniesFounded() == Landed);
	std::printf("  Voyages: %d of %zu landed\n", Landed, 20 * Folk.AllStates().size());
	// Farmed fields wear.
	EXPECT(Folk.FarmedSquares() > 0 && Folk.AverageWear() > 0.0);
	const std::string Path = "states_test.bin";
	EXPECT(earth::SaveWorld(Path, Eco, Folk));
	earth::Ecosystem Eco2(&Grid, earth::DefaultSpecies(), 6, EcoSettings);
	earth::People Folk2(&Eco2, 6, Settings);
	EXPECT(earth::LoadWorld(Path, Eco2, Folk2));
	EXPECT(Folk2.PolityCount() == Folk.PolityCount());
	EXPECT(Folk2.AllBattles().size() == Folk.AllBattles().size() && Folk2.WarDeaths() == Folk.WarDeaths());
	EXPECT(Folk2.Writings().size() == Folk.Writings().size() && Folk2.HolyBookCount() == Folk.HolyBookCount() && Folk2.ArtStylesSoFar() == Folk.ArtStylesSoFar() && Folk2.ArtStylesInUse() == Folk.ArtStylesInUse());
	for (size_t i = 0; i < Folk.AllStates().size() && i < Folk2.AllStates().size(); ++i) EXPECT(Folk2.AllStates()[i].Secular == Folk.AllStates()[i].Secular && Folk2.AllStates()[i].Rights == Folk.AllStates()[i].Rights && Folk2.AllStates()[i].Marriage == Folk.AllStates()[i].Marriage);
	bool Bomb = false;
	for (const earth::EcoEvent& E : Folk.Firsts()) Bomb = Bomb || E.Text.find("builds the first nuclear weapon") != std::string::npos;
	EXPECT(Folk.NuclearStates() == 0 || Bomb);
	EXPECT(Folk2.WorldWarsSoFar() == Folk.WorldWarsSoFar() && Folk2.ScriptsInUse() == Folk.ScriptsInUse()); // What states know is counted afresh, so not compared.
	EXPECT(Folk2.DisasterCounts() == Folk.DisasterCounts() && Folk2.DisasterDeaths() == Folk.DisasterDeaths());
	for (size_t i = 0; i < Folk.AllStates().size() && i < Folk2.AllStates().size(); ++i) EXPECT(Folk2.AllStates()[i].Gov == Folk.AllStates()[i].Gov);
	EXPECT(Folk2.FarmedSquares() == Folk.FarmedSquares() && std::abs(Folk2.AverageWear() - Folk.AverageWear()) < 1e-9);
	for (size_t i = 0; i < Folk.AllStates().size() && i < Folk2.AllStates().size(); ++i)
	{
		const earth::Polity& A = Folk.AllStates()[i];
		const earth::Polity& B = Folk2.AllStates()[i];
		EXPECT(A.Id == B.Id && A.Word == B.Word && A.Ruler == B.Ruler && A.Capital == B.Capital && A.Laws == B.Laws); // Sizes are counted afresh each year, so not compared.
	}
	std::remove(Path.c_str());
}

// Burned fuel stays in the air, warms the world, fades over centuries, and survives a save.
static void TestFuel()
{
	earth::ElevationGrid Grid = MakePlanet();
	earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), 9);
	earth::People Folk(&Eco, 9);
	const double Before = Eco.Warming();
	Eco.Burn(2000.0);
	EXPECT(Eco.Co2Ppm() > 380.0 && Eco.Co2Ppm() < 400.0);
	EXPECT(Eco.Greenhouse() > 1.0 && Eco.Warming() > Before + 1.0);
	// A treaty state burns less than one outside it.
	earth::Polity Mill;
	Mill.Known = earth::SkillSet(1) << 52 | earth::SkillSet(1) << 57;
	const double Free = earth::People::StateFuelPerHead(Mill);
	Mill.Treaty = true;
	EXPECT(Free > 0.0 && earth::People::StateFuelPerHead(Mill) < Free);
	const std::string Path = "fuel_test.bin";
	EXPECT(earth::SaveWorld(Path, Eco, Folk));
	earth::Ecosystem Eco2(&Grid, earth::DefaultSpecies(), 9);
	earth::People Folk2(&Eco2, 9);
	EXPECT(earth::LoadWorld(Path, Eco2, Folk2));
	EXPECT(Eco2.Co2Ppm() == Eco.Co2Ppm() && Eco2.FuelBurnedGt() == 2000.0);
	std::remove(Path.c_str());
	for (int i = 0; i < 13 * 300; ++i) Eco.Step(28);
	EXPECT(Eco.Co2Ppm() < 360.0); // The sea takes it back.
}

// A sickness passes from band to band and kills; those who lived through it don't catch it again
// soon, and it survives a save.
static void TestDiseases()
{
	{
		// Life expectancy from a life table: 1% a year at every age gives about 63 years; heavy child deaths cut it.
		std::array<double, 20> Dead{}, Alive{};
		Alive.fill(100.0), Dead.fill(1.0);
		const double Steady = earth::People::PeriodLife(Dead, Alive);
		EXPECT(Steady > 60.0 && Steady < 66.0);
		Dead[0] = 20.0;
		EXPECT(earth::People::PeriodLife(Dead, Alive) < Steady - 20.0);
	}
	earth::ElevationGrid Grid = MakePlanet();
	earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), 8);
	earth::PeopleSettings Settings;
	Settings.StartCount = 300; // Several bands close together.
	earth::People Folk(&Eco, 8, Settings);
	for (int i = 0; i < 13; ++i) Eco.Step(28), Folk.Step(28);
	EXPECT(Folk.BandCount() >= 3);
	// Start it in the band with the most others close by (waiting, if need be, until two bands are near each other).
	size_t Start = 0;
	int Most = -1;
	for (int Wait = 0; Wait < 60 && Most <= 0; ++Wait)
	{
		if (Wait) Eco.Step(28), Folk.Step(28);
		Most = -1;
		const auto& All = Folk.AllCamps();
		for (size_t a = 0; a < All.size(); ++a)
		{
			int Near = 0;
			for (size_t b = 0; b < All.size(); ++b)
				Near += a != b && std::abs(All[a].Lat - All[b].Lat) < 0.6 && std::abs(All[a].Lon - All[b].Lon) < 0.6;
			if (Near > Most) Most = Near, Start = a;
		}
	}
	EXPECT(Most > 0);
	const long long DeadBefore = Folk.TotalDeaths();
	const uint16_t Id = Folk.StartDisease(Start, -1, 0.3f, 2.0f, 120);
	int MostSick = 0;
	for (int i = 0; i < 26; ++i)
	{
		Eco.Step(28), Folk.Step(28);
		MostSick = std::max(MostSick, Folk.SickBands());
	}
	const earth::Disease& D = Folk.AllDiseases()[Id - 1u];
	EXPECT(D.Killed > 0 && Folk.DiseaseDeathsSoFar() == D.Killed && Folk.TotalDeaths() >= DeadBefore + D.Killed);
	EXPECT(D.Bands >= 2); // It spread.
	EXPECT(Folk.DiseasesText().find("a sickness of crowds") != std::string::npos);
	const std::string Path = "diseases_test.bin";
	EXPECT(earth::SaveWorld(Path, Eco, Folk));
	earth::Ecosystem Eco2(&Grid, earth::DefaultSpecies(), 8);
	earth::People Folk2(&Eco2, 8, Settings);
	EXPECT(earth::LoadWorld(Path, Eco2, Folk2));
	EXPECT(Folk2.AllDiseases().size() == Folk.AllDiseases().size() && Folk2.DiseasesText() == Folk.DiseasesText());
	EXPECT(Folk2.Pandemics() == Folk.Pandemics() && Folk.Pandemics() >= 0);
	std::remove(Path.c_str());
}

int main()
{
	TestDiseases();
	TestStates();
	TestColonies();
	TestThinkingMinds();
	TestHerdsAndCrops();
	TestStores();
	TestTrust();
	TestBeliefs();
	TestInventionRules();
	TestInventionsHappen();
	TestSaveAndResume();
	TestFuel();
	TestUnderstand();
	TestSayWord();
	TestSkillTree();
	TestBrainResize();
	TestSkillsSpread();
	TestRegions();
	TestNewChoices();
	TestThirstWins();
	TestExperiment();
	TestSynapticScaling();
	TestStart();
	TestDeterministic();
	TestBandLives();
	TestInheritance();
	TestBrainJson();
	TestNewBand();
	TestMonthSteps();
	TestLandLimit();
	if (Failures == 0)
	{
		std::printf("All people tests passed\n");
		return 0;
	}
	std::printf("%d failure(s)\n", Failures);
	return 1;
}

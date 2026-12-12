// Runs the simulation with no graphics, as fast as the CPU allows, and prints what happened.
//
//   earth315k_sim --years 100 --seed 315000 --data Content/Data --csv out/populations.csv --brain out/brain.json
#include "PlanetCore/DataFiles.h"
#include "PlanetCore/Ecosystem.h"
#include "PlanetCore/People.h"
#include "PlanetCore/WorldSave.h"
#include "Atlas.h"
#include "RunReport.h"
#include "StatesMap.h"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

static std::vector<uint32_t> BrainOf; // People asked for by id with --brain-of, each saved as brain_<id>.json beside the others.

// Saves the brain of the oldest NPC, who has had the longest to learn, and the biggest brain.
static const earth::Npc& SaveBrain(const earth::People& Folk, const std::string& Path)
{
	const size_t Slash = Path.find_last_of("/\\");
	for (uint32_t Id : BrainOf)
		if (const earth::Npc* P = Folk.Find(Id)) std::ofstream((Slash == std::string::npos ? std::string() : Path.substr(0, Slash + 1)) + "brain_" + std::to_string(Id) + ".json") << Folk.BrainJson(*P) << '\n';
	const earth::Npc* Oldest = &Folk.All()[0];
	for (const earth::Npc& P : Folk.All())
	{
		if (P.AgeDays > Oldest->AgeDays) Oldest = &P;
	}
	std::ofstream(Path) << Folk.BrainJson(*Oldest) << '\n';
	// And the biggest brain alive, next to it as name_biggest.json.
	const earth::Npc* Biggest = &Folk.All()[0];
	for (const earth::Npc& P : Folk.All())
	{
		if (P.BrainSize() > Biggest->BrainSize()) Biggest = &P;
	}
	const size_t Dot = Path.find_last_of('.');
	const std::string Big = Dot == std::string::npos ? Path + "_biggest" : Path.substr(0, Dot) + "_biggest" + Path.substr(Dot);
	std::ofstream(Big) << Folk.BrainJson(*Biggest) << '\n';
	return *Oldest;
}

// Ctrl+C (or closing the window) asks the run to save and stop at the end of the current year.
static volatile std::sig_atomic_t StopAsked = 0;
static void AskToStop(int) { StopAsked = 1; }

// "12000 years ago", "today", or "5000 years from now".
static std::string When(double YearsAgo)
{
	const long long N = std::llround(YearsAgo);
	return N > 0 ? std::to_string(N) + " years ago" : N == 0 ? std::string("today") : std::to_string(-N) + " years from now";
}

// out/stories.txt -> out/stories_today.txt
static std::string TodayName(const std::string& Path)
{
	const size_t Slash = Path.find_last_of("/\\");
	const size_t Dot = Path.find_last_of('.');
	const size_t At = Dot != std::string::npos && (Slash == std::string::npos || Dot > Slash) ? Dot : Path.size();
	return Path.substr(0, At) + "_today" + Path.substr(At);
}

static void CopyFile(const std::string& From, const std::string& To)
{
	std::ifstream In(From, std::ios::binary);
	if (In) std::ofstream(To, std::ios::binary) << In.rdbuf();
}

static bool FileExists(const std::string& Path)
{
	if (std::FILE* F = std::fopen(Path.c_str(), "rb"))
	{
		std::fclose(F);
		return true;
	}
	return false;
}

// Adds a column to a CSV an older build started, so a resumed run's new rows line up with its header.
// Older rows simply lack it, which the report reads as 0.
static void AddCsvColumn(const std::string& Path, const std::string& Name)
{
	std::string Head;
	{
		std::ifstream In(Path);
		if (!std::getline(In, Head) || ("," + Head + ",").find("," + Name + ",") != std::string::npos) return;
	}
	const std::string Tmp = Path + ".tmp";
	{
		std::ifstream In(Path, std::ios::binary);
		std::ofstream Out(Tmp, std::ios::binary);
		std::string Line;
		std::getline(In, Line);
		if (!Line.empty() && Line.back() == '\r') Line.pop_back();
		Out << Line << ',' << Name << '\n';
		if (In.peek() != std::char_traits<char>::eof()) Out << In.rdbuf();
		if (!Out) return; // Disk full or similar: keep the old file as it is.
	}
	std::remove(Path.c_str());
	std::rename(Tmp.c_str(), Path.c_str());
}

// The key moments of the run so far, oldest first: the world's events and the people's firsts,
// leaving out the many small ones (each new invention and each first hunt of a kind).
static void WriteHistory(const std::string& Path, const earth::Ecosystem& Eco, const earth::People& Folk)
{
	std::vector<std::pair<double, std::string>> Lines;
	for (const auto& E : Eco.Events()) Lines.emplace_back(E.Year, E.Text);
	for (const auto& F : Folk.Firsts())
		if (F.Text.rfind("First invention of", 0) != 0 && F.Text.find(" hunted (party of") == std::string::npos) Lines.emplace_back(F.Year, F.Text);
	std::stable_sort(Lines.begin(), Lines.end(), [](const auto& A, const auto& B) { return A.first < B.first; });
	std::ofstream O(Path);
	O << "The history of the world, from " << When(Eco.YearsAgo() + Eco.Years()) << " to " << When(Eco.YearsAgo()) << "\n\n";
	for (const auto& [Year, Text] : Lines) O << "Year " << static_cast<long long>(Year) << " (" << When(Eco.YearsAgo() + Eco.Years() - Year) << "): " << Text << "\n";
}

int main(int Argc, char** Argv)
{
	double Years = 100.0;
	unsigned long long Seed = 315000;
	std::string DataDir = "Content/Data";
	std::string CsvPath;
	double SeaLevel = -30.0;
	std::string BrainPath;
	std::string LanguagesPath;
	std::string StoriesPath;
	std::string InventionsPath;
	std::string ReportPath;
	std::string BeliefsPath;
	std::string AtlasPath;
	std::string SavePath;
	std::string ResumePath;
	std::string Experiment, ExperimentCsv = "experiment.csv";
	int SaveEvery = 1000;
	bool WithPeople = true;
	int FastDays = 1;
	int Minds = 0;
	std::string MindModel = "llama3.1:8b";
	earth::PeopleSettings PeopleCfg;
	earth::EcosystemSettings Settings;

	for (int i = 1; i < Argc; ++i)
	{
		const bool HasValue = i + 1 < Argc;
		if (!std::strcmp(Argv[i], "--years") && HasValue) Years = std::atof(Argv[++i]);
		else if (!std::strcmp(Argv[i], "--seed") && HasValue) Seed = std::strtoull(Argv[++i], nullptr, 10);
		else if (!std::strcmp(Argv[i], "--data") && HasValue) DataDir = Argv[++i];
		else if (!std::strcmp(Argv[i], "--csv") && HasValue) CsvPath = Argv[++i];
		else if (!std::strcmp(Argv[i], "--other-humans")) PeopleCfg.OtherHumans = true;
		else if (!std::strcmp(Argv[i], "--sea-level") && HasValue) SeaLevel = std::atof(Argv[++i]);
		else if (!std::strcmp(Argv[i], "--brain") && HasValue) BrainPath = Argv[++i];
		else if (!std::strcmp(Argv[i], "--brain-of") && HasValue)
			for (const char* C = Argv[++i]; *C;)
			{
				char* End = nullptr;
				BrainOf.push_back(static_cast<uint32_t>(std::strtoul(C, &End, 10)));
				C = *End ? End + 1 : End;
			}
		else if (!std::strcmp(Argv[i], "--no-people")) WithPeople = false;
		else if (!std::strcmp(Argv[i], "--fast") && HasValue) FastDays = std::atoi(Argv[++i]);
		else if (!std::strcmp(Argv[i], "--max-people") && HasValue) PeopleCfg.MaxPeople = std::atoi(Argv[++i]);
		else if (!std::strcmp(Argv[i], "--density") && HasValue) PeopleCfg.PeoplePerKm2 = std::atof(Argv[++i]);
		else if (!std::strcmp(Argv[i], "--start") && HasValue) Settings.StartYearsAgo = std::atof(Argv[++i]);
		else if (!std::strcmp(Argv[i], "--no-ice-ages")) Settings.IceAges = false;
		else if (!std::strcmp(Argv[i], "--languages") && HasValue) LanguagesPath = Argv[++i];
		else if (!std::strcmp(Argv[i], "--stories") && HasValue) StoriesPath = Argv[++i];
		else if (!std::strcmp(Argv[i], "--inventions") && HasValue) InventionsPath = Argv[++i];
		else if (!std::strcmp(Argv[i], "--report") && HasValue) ReportPath = Argv[++i];
		else if (!std::strcmp(Argv[i], "--beliefs") && HasValue) BeliefsPath = Argv[++i];
		else if (!std::strcmp(Argv[i], "--atlas") && HasValue) AtlasPath = Argv[++i];
		else if (!std::strcmp(Argv[i], "--save") && HasValue) SavePath = Argv[++i];
		else if (!std::strcmp(Argv[i], "--save-every") && HasValue) SaveEvery = std::max(1, std::atoi(Argv[++i]));
		else if (!std::strcmp(Argv[i], "--resume") && HasValue) ResumePath = Argv[++i];
		else if (!std::strcmp(Argv[i], "--experiment") && HasValue) Experiment = Argv[++i];
		else if (!std::strcmp(Argv[i], "--experiment-csv") && HasValue) ExperimentCsv = Argv[++i];
		else if (!std::strcmp(Argv[i], "--minds") && HasValue) Minds = std::max(0, std::atoi(Argv[++i]));
		else if (!std::strcmp(Argv[i], "--mind-model") && HasValue) MindModel = Argv[++i];
		else
		{
			std::printf("Usage: earth315k_sim [--years N] [--seed S] [--data folder] [--csv file] [--sea-level metres] [--brain file.json] [--brain-of id,id,...] [--no-people] [--fast days] [--max-people N] [--density D] [--start years-ago] [--no-ice-ages] [--languages file.txt] [--stories file.txt] [--inventions file.txt] [--report file.html] [--beliefs file.txt] [--atlas file.html] [--save file.bin] [--save-every years] [--resume file.bin] [--other-humans] [--minds N] [--mind-model name] [--experiment lesion=R|curiosity=F|learning=F|imitation=F --experiment-csv file.csv]\n");
			std::printf("  --fast N        move everything N days at a time (1..30): coarser, much faster\n");
			std::printf("  --max-people N  never more than N people (default: no limit but the land)\n");
			std::printf("  --density D     people a square km of the greenest land can feed (default %g)\n", PeopleCfg.PeoplePerKm2);
			std::printf("  --start N       begin N years ago (default 315000); sea level and ice follow Earth's history\n");
			std::printf("  --save F        save the whole world to F every --save-every years (default 1000), and when stopped\n");
			std::printf("  --resume F      carry on from a save instead of starting over; --years is then the year to run to\n");
			std::printf("  --report F      write an HTML report with charts and a scorecard against real history (needs --csv)\n");
			std::printf("  --atlas F       keep a map of languages, beliefs and people over time in F (an HTML page) and F.js\n");
			std::printf("  --other-humans  add Neanderthals, Denisovans and other kinds of human in their real homes (experimental)\n");
			std::printf("  --minds N       each lived year, the most inventive person in the N biggest bands thinks with a real mind:\n");
			std::printf("                  a local AI model served by Ollama (https://ollama.com), free and offline. Off by default\n");
			std::printf("  --mind-model M  the Ollama model to think with (default llama3.1:8b); thoughts are kept in minds.txt\n");
			std::printf("  A run can go past today into the future (say --years 1000000000). As it reaches today it keeps a copy\n");
			std::printf("  of every output, named ..._today; after that it ends early if every species dies out\n");
			std::printf("  To stop and save: press Ctrl+C, or create a file named F.stop next to the save\n");
			return 1;
		}
	}

	earth::ElevationGrid Grid;
	if (!earth::LoadElevationGrid(DataDir, "global", Grid))
	{
		std::printf("Could not load %s/global.json and global.bin. Run tools/prepare_elevation.py first.\n", DataDir.c_str());
		return 1;
	}

	// Real climate, if tools/prepare_climate.py has been run; otherwise a rough one from latitude.
	earth::ElevationGrid Temperature, Rain;
	if (earth::LoadElevationGrid(DataDir, "temperature", Temperature) && earth::LoadElevationGrid(DataDir, "rain", Rain))
	{
		Settings.Temperature = &Temperature;
		Settings.Rain = &Rain;
		std::printf("Using the real climate in %s (temperature and rain)\n", DataDir.c_str());
	}
	else
	{
		std::printf("No climate data in %s: using a rough climate from latitude. Run tools/prepare_climate.py for the real one.\n", DataDir.c_str());
	}
	Settings.SeaLevelMeters = SeaLevel;
	earth::Ecosystem Eco(&Grid, earth::DefaultSpecies(), Seed, Settings);
	const auto& Species = Eco.GetSpecies();
	earth::People Folk(&Eco, Seed, PeopleCfg);
	earth::space::Colonies Space(Seed);
	size_t FirstsShown = 0;
	size_t EventsShown = 0;
	size_t SpaceShown = 0;
	int FirstYear = 0;
	if (!ResumePath.empty())
	{
		if (!earth::LoadWorld(ResumePath, Eco, Folk, &Space))
		{
			std::printf("Could not read the save %s. It may be missing, damaged or from a newer version.\n", ResumePath.c_str());
			return 1;
		}
		FirstYear = static_cast<int>(std::lround(Eco.Years()));
		EventsShown = Eco.Events().size();
		SpaceShown = Space.Events().size();
		FirstsShown = Folk.Firsts().size() - 1;
		std::printf("Carrying on from %s at year %d (%d years ago), with %d people.\n", ResumePath.c_str(), FirstYear, static_cast<int>(Eco.YearsAgo()), Folk.Alive());
	}
	// A brain experiment works on a copy of a saved world in memory: the save is only read, never written.
	std::ofstream ExpCsv;
	if (!Experiment.empty())
	{
		if (ResumePath.empty())
		{
			std::printf("--experiment needs --resume <save> to start from.\n");
			return 1;
		}
		if (!Folk.Treat(Experiment))
		{
			std::printf("Unknown experiment %s. Try lesion=0..5 or a region name (amygdala, sensory, prefrontal...), curiosity=F, learning=F or imitation=F.\n", Experiment.c_str());
			return 1;
		}
		SavePath.clear();
		ExpCsv.open(ExperimentCsv);
		ExpCsv << earth::People::ExperimentHeader() << Folk.ExperimentRows(FirstYear);
		std::printf("Experiment %s on half of the %d people alive; the other half are the controls. Results in %s. The save is not changed.\n",
			Experiment.c_str(), Folk.Alive(), ExperimentCsv.c_str());
	}
	if (WithPeople)
	{
		std::printf("The land can feed about %.0f people.\n", Folk.LandCapacity());
	}
	std::ofstream Csv;
	// Every session of a run is logged next to its outputs: which build, seed and settings made it.
	const std::string FirstOutput = !SavePath.empty() ? SavePath : !CsvPath.empty() ? CsvPath : ReportPath;
	const std::string RunLog = FirstOutput.empty() ? "" : FolderOf(FirstOutput) + "runs.txt";
	std::string Args;
	for (int i = 1; i < Argc; ++i) Args += std::string(i > 1 ? " " : "") + Argv[i];
	const std::string Label = std::string("Build ") + kSimVersion + ", seed " + std::to_string(Seed);
	AppendRunLog(RunLog, (ResumePath.empty() ? "Started    " : "Resumed    ") + Label + " (save format " + std::to_string(earth::kSaveVersion) +
		") at year " + std::to_string(FirstYear) + ". Arguments: " + Args);
	// The atlas starts afresh with a new run and grows with each session of a resumed one.
	const std::string AtlasJs = AtlasPath + ".js";
	size_t AtlasFirsts = ResumePath.empty() ? 0 : Folk.Firsts().size();
	if (!AtlasPath.empty() && ResumePath.empty()) std::remove(AtlasJs.c_str());
	auto Report = [&](int Y)
	{
		if (!ReportPath.empty() && !CsvPath.empty())
		{
			Csv.flush();
			std::vector<earth::EcoEvent> World = Eco.Events();
			for (const auto& E : Space.Events()) World.push_back({E.When + Eco.YearsAgo() + Eco.Years(), E.Text});
			WriteReport(ReportPath, CsvPath, Eco.YearsAgo() + Eco.Years(), Y, Folk.Firsts(), Label, World);
		}
	};
	if (!SavePath.empty())
	{
		std::signal(SIGINT, AskToStop);
		std::signal(SIGTERM, AskToStop);
#ifdef SIGBREAK
		std::signal(SIGBREAK, AskToStop); // Closing the console window on Windows.
#endif
	}
	const std::string StopFile = SavePath + ".stop";
	auto Save = [&](int Y)
	{
		if (SavePath.empty()) return;
		if (earth::SaveWorld(SavePath, Eco, Folk, &Space))
		{
			std::printf("  Saved the world at year %d to %s\n", Y, SavePath.c_str());
		}
		else
		{
			std::printf("  Could not save the world to %s; the last good save is kept\n", SavePath.c_str());
		}
	};

	// The states' history: a snapshot every 10 lived years once there are any (see StatesMap.h).
	const std::string StatesJs = FirstOutput.empty() || !WithPeople ? std::string() : FolderOf(FirstOutput) + "states_history.js";
	size_t StateEventsDone = FileExists(StatesJs) ? Folk.Firsts().size() : 0;
	if (!StatesJs.empty()) WriteStatesPage(FolderOf(FirstOutput) + "states.html", "states_history.js");
	const std::string MindsLog = (FirstOutput.empty() ? std::string() : FolderOf(FirstOutput)) + "minds.txt";
	const earth::Thinker Mind = earth::minds::OllamaThinker(MindModel, MindsLog + ".request.json");
	if (Minds > 0) std::printf("Thinking minds: %d a year, with %s through Ollama; thoughts go to %s\n", Minds, MindModel.c_str(), MindsLog.c_str());
	auto ShowSpace = [&]
	{
		for (; SpaceShown < Space.Events().size(); ++SpaceShown)
			std::printf("  %s: %s\n", When(-Space.Events()[SpaceShown].When).c_str(), Space.Events()[SpaceShown].Text.c_str());
	};

	const bool Appending = FirstYear > 0 && FileExists(CsvPath);
	if (!CsvPath.empty() && Appending)
	{
		AddCsvColumn(CsvPath, "polities");
		AddCsvColumn(CsvPath, "sick_bands");
		AddCsvColumn(CsvPath, "disease_deaths");
		AddCsvColumn(CsvPath, "trade_routes");
		AddCsvColumn(CsvPath, "trade_per_year");
		AddCsvColumn(CsvPath, "city_people");
		AddCsvColumn(CsvPath, "biggest_city");
		AddCsvColumn(CsvPath, "war_deaths");
		AddCsvColumn(CsvPath, "refugees");
		AddCsvColumn(CsvPath, "co2_ppm");
		AddCsvColumn(CsvPath, "fuel_gt_per_year");
		AddCsvColumn(CsvPath, "soil_wear");
		AddCsvColumn(CsvPath, "forest_cleared_km2");
		AddCsvColumn(CsvPath, "literacy");
		AddCsvColumn(CsvPath, "universities");
		AddCsvColumn(CsvPath, "life_expectancy");
		AddCsvColumn(CsvPath, "births_per_1000");
		AddCsvColumn(CsvPath, "deaths_per_1000");
		AddCsvColumn(CsvPath, "colonies");
		AddCsvColumn(CsvPath, "writings");
		AddCsvColumn(CsvPath, "monuments");
		AddCsvColumn(CsvPath, "republics");
		AddCsvColumn(CsvPath, "democracies");
		AddCsvColumn(CsvPath, "dictatorships");
		AddCsvColumn(CsvPath, "revolutions");
		AddCsvColumn(CsvPath, "gini");
		AddCsvColumn(CsvPath, "slave_states");
		AddCsvColumn(CsvPath, "disaster_deaths");
		AddCsvColumn(CsvPath, "thinker_schools");
		AddCsvColumn(CsvPath, "world_wars");
		AddCsvColumn(CsvPath, "nuclear_states");
		AddCsvColumn(CsvPath, "welfare");
		AddCsvColumn(CsvPath, "language_families");
		AddCsvColumn(CsvPath, "scripts");
		AddCsvColumn(CsvPath, "real_population");
		AddCsvColumn(CsvPath, "holy_books");
		AddCsvColumn(CsvPath, "secular_states");
		AddCsvColumn(CsvPath, "nonbelievers");
		AddCsvColumn(CsvPath, "theocracies");
		AddCsvColumn(CsvPath, "art_styles");
		AddCsvColumn(CsvPath, "rail_states");
		AddCsvColumn(CsvPath, "air_states");
		AddCsvColumn(CsvPath, "telegraph_states");
		AddCsvColumn(CsvPath, "treaty_states");
		AddCsvColumn(CsvPath, "clean_energy_share");
		AddCsvColumn(CsvPath, "parks");
		AddCsvColumn(CsvPath, "crime_rate");
		AddCsvColumn(CsvPath, "crime_deaths");
		AddCsvColumn(CsvPath, "women_vote_states");
		AddCsvColumn(CsvPath, "world_games");
		AddCsvColumn(CsvPath, "famines");
		AddCsvColumn(CsvPath, "famine_relief_kg");
		AddCsvColumn(CsvPath, "space_states");
		AddCsvColumn(CsvPath, "migrants");
		AddCsvColumn(CsvPath, "diaspora_bands");
		AddCsvColumn(CsvPath, "dynasties");
		AddCsvColumn(CsvPath, "royal_weddings");
		AddCsvColumn(CsvPath, "succession_wars");
		AddCsvColumn(CsvPath, "pandemics");
		AddCsvColumn(CsvPath, "market_states");
		AddCsvColumn(CsvPath, "market_crashes");
		AddCsvColumn(CsvPath, "hyperinflations");
		AddCsvColumn(CsvPath, "inflation");
		AddCsvColumn(CsvPath, "constitution_states");
		AddCsvColumn(CsvPath, "no_death_penalty_states");
		AddCsvColumn(CsvPath, "executions");
		AddCsvColumn(CsvPath, "world_court");
		AddCsvColumn(CsvPath, "holy_wars");
		AddCsvColumn(CsvPath, "conversions");
		AddCsvColumn(CsvPath, "reformations");
		AddCsvColumn(CsvPath, "persecuted_bands");
		AddCsvColumn(CsvPath, "tolerant_states");
		AddCsvColumn(CsvPath, "compulsory_school_states");
		AddCsvColumn(CsvPath, "girls_school_states");
		AddCsvColumn(CsvPath, "farmer_share");
		AddCsvColumn(CsvPath, "readers_share");
		AddCsvColumn(CsvPath, "soldiers");
		AddCsvColumn(CsvPath, "factory_workers");
		AddCsvColumn(CsvPath, "scientists");
		AddCsvColumn(CsvPath, "deaths_illness_age");
		AddCsvColumn(CsvPath, "deaths_predators");
		AddCsvColumn(CsvPath, "deaths_hunger");
		AddCsvColumn(CsvPath, "deaths_thirst");
		AddCsvColumn(CsvPath, "deaths_injury");
		AddCsvColumn(CsvPath, "chieftain_states");
		AddCsvColumn(CsvPath, "monarchies");
		AddCsvColumn(CsvPath, "enslaved_share");
		AddCsvColumn(CsvPath, "middling_share");
		AddCsvColumn(CsvPath, "elite_share");
		AddCsvColumn(CsvPath, "rose_in_station");
		AddCsvColumn(CsvPath, "protests");
		AddCsvColumn(CsvPath, "adult_height_cm");
		AddCsvColumn(CsvPath, "vaccinated_share");
		AddCsvColumn(CsvPath, "inheritances");
		AddCsvColumn(CsvPath, "biggest_family_line");
		AddCsvColumn(CsvPath, "married_share");
		AddCsvColumn(CsvPath, "divorces");
		AddCsvColumn(CsvPath, "students");
		AddCsvColumn(CsvPath, "retired");
		for (const char* Col : {"deaths_under5", "deaths_5_14", "deaths_15_49", "deaths_50_plus", "thirst_death_water", "well_bands", "aqueduct_states", "sanitation_states", "rumours", "debunked_rumours", "free_press_states", "moral_god_states", "music_bands", "cultures", "artifacts_buried", "artifacts_found", "artifacts_destroyed", "hunger_death_lat", "hunger_death_forage_kg", "hunger_death_store_kg", "hunger_death_in_state", "hunger_death_under5", "hunger_death_band_size"}) AddCsvColumn(CsvPath, Col);
		Csv.open(CsvPath, std::ios::app);
	}
	else if (!CsvPath.empty())
	{
		Csv.open(CsvPath);
		Csv << "year,plant_cover,people,bands,skills_known,average_brain,biggest_brain,sea_level_m,languages";
		for (const auto& S : Species) Csv << ',' << '"' << S.Name << '"';
		Csv << ",inventions,beliefs,religions,kindness,curiosity";
		for (size_t k = 1; k < earth::OtherKinds().size(); ++k) Csv << ',' << '"' << earth::OtherKinds()[k].Plural << '"';
		Csv << ",offworld_people,polities,sick_bands,disease_deaths,trade_routes,trade_per_year,city_people,biggest_city,war_deaths,refugees,co2_ppm,fuel_gt_per_year,soil_wear,forest_cleared_km2,literacy,universities,life_expectancy,births_per_1000,deaths_per_1000,colonies,writings,monuments,republics,democracies,dictatorships,revolutions,gini,slave_states,disaster_deaths,thinker_schools,world_wars,nuclear_states,welfare,language_families,scripts,real_population,holy_books,secular_states,nonbelievers,theocracies,art_styles,rail_states,air_states,telegraph_states,treaty_states,clean_energy_share,parks,crime_rate,crime_deaths,women_vote_states,world_games,famines,famine_relief_kg,space_states,migrants,diaspora_bands,dynasties,royal_weddings,succession_wars,pandemics,market_states,market_crashes,hyperinflations,inflation,constitution_states,no_death_penalty_states,executions,world_court,holy_wars,conversions,reformations,persecuted_bands,tolerant_states,compulsory_school_states,girls_school_states,farmer_share,readers_share,soldiers,factory_workers,scientists,deaths_illness_age,deaths_predators,deaths_hunger,deaths_thirst,deaths_injury,chieftain_states,monarchies,enslaved_share,middling_share,elite_share,rose_in_station,protests,adult_height_cm,vaccinated_share,inheritances,biggest_family_line,married_share,divorces,students,retired,deaths_under5,deaths_5_14,deaths_15_49,deaths_50_plus,thirst_death_water,well_bands,aqueduct_states,sanitation_states,rumours,debunked_rumours,free_press_states,moral_god_states,music_bands,cultures,artifacts_buried,artifacts_found,artifacts_destroyed,hunger_death_lat,hunger_death_forage_kg,hunger_death_store_kg,hunger_death_in_state,hunger_death_under5,hunger_death_band_size\n";
	}

	const auto Start = std::chrono::steady_clock::now();
	// Life on Earth ends in about a billion years, when the brightening Sun boils the oceans away.
	const int PlanetDies = static_cast<int>(Eco.YearsAgo() + Eco.Years() + 1.0e9);
	const int TotalYears = static_cast<int>(std::min(Years, static_cast<double>(PlanetDies)));
	// Years actually lived; the same as the year until deep time starts skipping, and it keeps outputs and saves at a steady pace.
	int Lived = FirstYear > 0 ? FirstYear + 1 : 0;
	for (int Y = FirstYear > 0 ? FirstYear + 1 : 0; Y <= TotalYears; ++Y)
	{
		for (int D = 0; Y > 0 && D < 365;)
		{
			const int Days = std::min(std::clamp(FastDays, 1, 30), 365 - D);
			Eco.Step(Days);
			if (WithPeople)
			{
				Folk.Step(Days);
			}
			D += Days;
		}
		if (Minds > 0 && WithPeople && Folk.Alive() > 0)
		{
			const std::string Thought = Folk.Think(Mind, Minds);
			if (!Thought.empty()) std::ofstream(MindsLog, std::ios::app) << Thought;
			if (Folk.Thoughts().Asked >= 3 && Folk.Thoughts().Answered == 0)
			{
				std::printf("  No mind answered. Is Ollama running, with the model %s? (ollama pull %s) Thinking minds are off for the rest of this session.\n",
					MindModel.c_str(), MindModel.c_str());
				Minds = 0;
			}
		}
		if (Eco.YearsAgo() < 0.0) Space.Advance(-Eco.YearsAgo(), Folk.AliveOfKind(0), Folk.StateSkills());
		if (ExpCsv) ExpCsv << Folk.ExperimentRows(Y) << std::flush;
		if (Csv)
		{
			Csv << Y << ',' << Eco.AverageLandCover() << ',' << Folk.Alive() << ',' << Folk.BandCount() << ',' << Folk.SkillsKnown() << ','
				<< Folk.AverageBrain() << ',' << Folk.BiggestBrain() << ',' << Eco.SeaLevelChange() << ',' << Folk.Languages();
			for (size_t s = 0; s < Species.size(); ++s) Csv << ',' << static_cast<long long>(Eco.CountOf(static_cast<int>(s)));
			Csv << ',' << Folk.InventionsKnown() << ',' << Folk.BeliefsHeld() << ',' << Folk.Religions() << ',' << Folk.AverageKindness() << ','
				<< Folk.AverageCuriosity();
			for (size_t k = 1; k < earth::OtherKinds().size(); ++k) Csv << ',' << Folk.AliveOfKind(static_cast<int>(k));
			const auto Jobs = Folk.JobCounts();
			Csv << ',' << static_cast<long long>(Space.Alive()) << ',' << Folk.PolityCount() << ',' << Folk.SickBands() << ',' << Folk.DiseaseDeathsSoFar() << ',' << Folk.TradeRoutes() << ',' << static_cast<long long>(Folk.WorldTradePerYear()) << ',' << Folk.CityPeopleTotal() << ',' << Folk.BiggestCity() << ',' << Folk.WarDeaths() << ',' << Folk.WarRefugees() << ',' << Eco.Co2Ppm() << ',' << Folk.FuelPerYear() << ',' << Folk.AverageWear() << ',' << static_cast<long long>(Folk.ForestClearedKm2()) << ',' << Folk.WorldLiteracy() << ',' << Folk.WorldUniversities() << ',' << Folk.LifeExpectancyYears() << ',' << Folk.BirthsPer1000() << ',' << Folk.DeathsPer1000() << ',' << Folk.ColoniesFounded() << ',' << Folk.Writings().size() << ',' << Folk.MonumentsBuilt() << ',' << Folk.StatesRuledBy(earth::Republic) << ',' << Folk.StatesRuledBy(earth::Democracy) << ',' << Folk.StatesRuledBy(earth::Dictatorship) << ',' << Folk.RevolutionsSoFar() << ',' << Folk.WorldGini() << ',' << Folk.SlaveStates() << ',' << Folk.DisasterDeaths() << ',' << Folk.ThinkerSchools() << ',' << Folk.WorldWarsSoFar() << ',' << Folk.NuclearStates() << ',' << Folk.WorldWelfare() << ',' << Folk.LanguageFamilies() << ',' << Folk.ScriptsInUse() << ',' << static_cast<long long>(Folk.RealPopulation()) << ',' << Folk.HolyBookCount() << ',' << Folk.SecularStates() << ',' << Folk.Nonbelievers() << ',' << Folk.StatesRuledBy(earth::Theocracy) << ',' << Folk.ArtStylesInUse() << ',' << Folk.StatesUsing("railways") << ',' << Folk.StatesUsing("flight") << ',' << Folk.StatesUsing("telegraph") << ',' << Folk.TreatyStates() << ',' << Folk.CleanEnergyShare() << ',' << Folk.ParksMade() << ',' << Folk.WorldCrimeRate() << ',' << Folk.CrimeDeaths() << ',' << Folk.StatesWithRights(3) << ',' << Folk.WorldGamesHeld() << ',' << Folk.FaminesSoFar() << ',' << static_cast<long long>(Folk.FamineReliefKg()) << ',' << Folk.SpaceStates() << ',' << Folk.MigrantsSoFar() << ',' << Folk.DiasporaBands() << ',' << Folk.DynastiesSoFar() << ',' << Folk.RoyalWeddingsSoFar() << ',' << Folk.SuccessionWarsSoFar() << ',' << Folk.Pandemics() << ',' << Folk.MarketStates() << ',' << Folk.CrashesSoFar() << ',' << Folk.HyperinflationsSoFar() << ',' << Folk.WorldInflation() << ',' << Folk.ConstitutionStates() << ',' << Folk.NoDeathPenaltyStates() << ',' << Folk.ExecutionsSoFar() << ',' << Folk.HasWorldCourt() << ',' << Folk.HolyWarsSoFar() << ',' << Folk.ConversionsSoFar() << ',' << Folk.ReformationsSoFar() << ',' << Folk.PersecutedSoFar() << ',' << Folk.TolerantStates() << ',' << Folk.CompulsoryStates() << ',' << Folk.StatesWithRights(2) << ',' << Folk.WorldFarmShare() << ',' << Folk.WorldReaders() << ',' << Jobs[earth::People::JobSoldier] << ',' << Jobs[earth::People::JobFactoryWorker] << ',' << Jobs[earth::People::JobScientist];
			for (int c = 0; c < 5; ++c) Csv << ',' << Folk.DeathsOf(c);
			Csv << ',' << Folk.StatesRuledBy(earth::Chieftain) << ',' << Folk.StatesRuledBy(earth::Monarchy) << ',' << Folk.StationShare(0) << ',' << Folk.StationShare(2) << ',' << Folk.StationShare(3) << ',' << Folk.RisesInStation() << ',' << Folk.ProtestsSoFar() << ',' << Folk.MeanAdultHeight() << ',' << Folk.VaccinatedShare() << ',' << Folk.InheritancesSoFar() << ',' << Folk.BiggestLine().second << ',' << Folk.MarriedShareOfAdults() << ',' << Folk.DivorcesSoFar() << ',' << Jobs[earth::People::JobStudent] << ',' << Jobs[earth::People::JobRetired] << ',' << Folk.DeathsAged(0, 5) << ',' << Folk.DeathsAged(5, 15) << ',' << Folk.DeathsAged(15, 50) << ',' << Folk.DeathsAged(50, 0) << ',' << Folk.ThirstDeathWater() << ',' << Folk.WellBands() << ',' << Folk.AqueductStates() << ',' << Folk.SanitationStates() << ',' << Folk.RumoursSoFar() << ',' << Folk.DebunkedSoFar() << ',' << Folk.FreePressStates() << ',' << Folk.MoralGodStates() << ',' << Folk.MusicBands() << ',' << Folk.Cultures() << ',' << Folk.RelicsIn(earth::Relic::Buried) << ',' << Folk.RelicsIn(earth::Relic::Found) << ',' << Folk.RelicsIn(earth::Relic::Destroyed);
			for (int h = 0; h < 6; ++h) Csv << ',' << Folk.HungerDeath(h);
			Csv << '\n';
			Csv.flush();
		}
		// The brain lab, every 10 years: the two brains with their experiments, the watched people's recordings, and brain statistics.
		if (!BrainPath.empty() && Folk.Alive() > 0 && Lived % 10 == 0)
		{
			SaveBrain(Folk, BrainPath);
			std::ofstream(FolderOf(BrainPath) + "brain_traces.json") << Folk.BrainTracesJson() << '\n';
			const std::string Stats = FolderOf(BrainPath) + "brain_stats.csv";
			const bool Fresh = !FileExists(Stats);
			for (const char* Col : {"dopamine", "serotonin", "cortisol", "noradrenaline", "oxytocin", "hypothalamus", "amygdala", "social_cortex", "sensory_cortex", "brainstem", "prefrontal", "excitatory_share", "episodes", "memory_strength", "sleep_replays", "working_span", "epilepsy", "depression", "ptsd", "dementia", "brain_injury", "encephalitis", "alcohol_addiction", "silenced_neurons", "seizures", "eeg_delta", "eeg_theta", "eeg_alpha", "eeg_beta", "eeg_gamma", "sex_hormone", "growth_hormone", "attention_focus", "problem_solving", "planning", "theory_of_mind", "cognition_composite", "cognition_sd", "left_handed", "drug_addiction", "tobacco_users", "caffeine_users", "opium_users", "cannabis_users", "friends", "rivals", "married", "openness", "conscientiousness", "extraversion", "agreeableness", "neuroticism"}) AddCsvColumn(Stats, Col);
			std::ofstream Out(Stats, std::ios::app);
			if (Fresh) Out << earth::People::BrainStatsHeader();
			Out << Folk.BrainStatsRows(Y);
		}
		if (!StatesJs.empty() && Folk.PolityCount() > 0 && Lived % 10 == 0)
		{
			AppendStatesFrame(StatesJs, Eco, Folk, Y, StateEventsDone);
			std::ofstream(FolderOf(FirstOutput) + "polities.txt") << "Year " << Y << ", " << When(Eco.YearsAgo()) << ": the states of the world, biggest first\n\n" << Folk.StatesText();
		}
		// At least every 1,000 years, so long runs can be followed while they go.
		const int Every = std::min(1000, TotalYears >= 100 ? TotalYears / 10 : 10);
		const bool Today = Eco.YearsAgo() <= 0.0 && Eco.YearsAgo() + 1.0 > 0.0;
		if (Lived % Every == 0 || Y == TotalYears || Today)
		{
			std::printf("Year %6d (%s): %8.0f animals in %5zu groups, %2d species, plants %3.0f%%, %d people in %d bands\n", Y,
				When(Eco.YearsAgo()).c_str(), Eco.TotalAnimals(), Eco.Groups().size(), Eco.SpeciesAliveCount(), Eco.AverageLandCover() * 100.0,
				Folk.Alive(), Folk.BandCount());
			std::printf("            Sea level %+.0f m from today, ice age strength %.0f%%\n", Eco.SeaLevelChange(), Eco.IceCover() * 100.0);
			if (Space.Count() > 0) std::printf("            Beyond Earth: %.0f people in %d colonies\n", Space.Alive(), Space.Count());
			if (WithPeople)
			{
				std::printf("            %d skills and %d inventions known, brains of %.1f hidden neurons on average (biggest %d), %d languages, %d beliefs (%d religions)\n",
					Folk.SkillsKnown(), Folk.InventionsKnown(), Folk.AverageBrain(), Folk.BiggestBrain(), Folk.Languages(), Folk.BeliefsHeld(), Folk.Religions());
				std::string Others;
				for (size_t k = 1; k < earth::OtherKinds().size(); ++k)
				{
					const int N = Folk.AliveOfKind(static_cast<int>(k));
					if (N > 0) Others += (Others.empty() ? "" : ", ") + std::to_string(N) + " " + earth::OtherKinds()[k].Plural;
				}
				if (!Others.empty()) std::printf("            NPCs: %d; other kinds of human: %s\n", Folk.AliveOfKind(0), Others.c_str());
				if (!Folk.AllDiseases().empty())
					std::printf("            %zu sicknesses so far, %d bands sick now, %lld deaths from sickness\n", Folk.AllDiseases().size(), Folk.SickBands(), Folk.DiseaseDeathsSoFar());
				if (Folk.PolityCount() > 0) std::printf("            %d states (chiefdoms, kingdoms, empires and nations)\n", Folk.PolityCount());
			}
			if (!LanguagesPath.empty() && Folk.Alive() > 0)
			{
				std::ofstream(LanguagesPath) << "Year " << Y << ", " << When(Eco.YearsAgo()) << "\n\n" << Folk.LanguagesText();
			}
			Report(Y);
			if (!AtlasPath.empty() && WithPeople)
			{
				AppendAtlasFrame(AtlasJs, Eco, Folk, Y, AtlasFirsts);
				const size_t Slash = AtlasJs.find_last_of("/\\");
				WriteAtlasPage(AtlasPath, Slash == std::string::npos ? AtlasJs : AtlasJs.substr(Slash + 1));
			}
			if (!BeliefsPath.empty())
			{
				std::ofstream(BeliefsPath) << "Year " << Y << ", " << When(Eco.YearsAgo()) << ": what the people believe\n\n" << Folk.BeliefsText();
			}
			if (!InventionsPath.empty())
			{
				std::ofstream(InventionsPath) << "Year " << Y << ", " << When(Eco.YearsAgo()) << ": things made from materials, oldest first\n\n" << Folk.InventionsText();
			}
			if (WithPeople && Folk.PolityCount() > 0 && !FirstOutput.empty())
			{
				std::ofstream(FolderOf(FirstOutput) + "polities.txt") << "Year " << Y << ", " << When(Eco.YearsAgo()) << ": the states of the world, biggest first\n\n" << Folk.StatesText();
				std::ofstream(FolderOf(FirstOutput) + "wars.txt") << "Year " << Y << ", " << When(Eco.YearsAgo()) << ": the latest battles and sieges, newest first\n\n" << Folk.BattlesText();
				std::ofstream(FolderOf(FirstOutput) + "cities.txt") << "Year " << Y << ", " << When(Eco.YearsAgo()) << ": the cities of the world, biggest first\n\n" << Folk.CitiesText();
			}
			if (WithPeople && !Folk.AllHistory().empty() && !FirstOutput.empty())
			{
				std::ofstream(FolderOf(FirstOutput) + "chronicle.json") << Folk.ChronicleJson();
				std::ofstream(FolderOf(FirstOutput) + "history.txt") << Folk.HistoryText();
				std::ofstream(FolderOf(FirstOutput) + "artifacts.json") << Folk.ArtifactsJson();
				std::ofstream(FolderOf(FirstOutput) + "lost_forever.txt") << Folk.LostForeverText();
			}
			if (WithPeople && !Folk.Writings().empty() && !FirstOutput.empty())
			{
				std::ofstream(FolderOf(FirstOutput) + "library.txt") << "Year " << Y << ", " << When(Eco.YearsAgo()) << ": everything the thinking minds have written down, oldest first\n\n" << Folk.LibraryText();
			}
			if (WithPeople && !Folk.AllDiseases().empty() && !FirstOutput.empty())
			{
				std::ofstream(FolderOf(FirstOutput) + "diseases.txt") << "Year " << Y << ", " << When(Eco.YearsAgo()) << ": the sicknesses of the world, deadliest first\n\n" << Folk.DiseasesText();
			}
			if (!StoriesPath.empty())
			{
				std::ofstream(StoriesPath) << "Year " << Y << ", " << When(Eco.YearsAgo()) << ": the people who made a difference\n\n" << Folk.StoriesText();
			}
			if (!BrainPath.empty() && Folk.Alive() > 0)
			{
				SaveBrain(Folk, BrainPath);
			}
		}
		if (Today)
		{
			// Keep the world as it stands today, before the run goes on into the future.
			for (const std::string* P : {&ReportPath, &LanguagesPath, &BeliefsPath, &InventionsPath, &StoriesPath, &BrainPath, &CsvPath, &AtlasPath})
				if (!P->empty()) CopyFile(*P, TodayName(*P));
			if (!AtlasPath.empty()) CopyFile(AtlasJs, TodayName(AtlasPath) + ".js");
			if (!SavePath.empty()) earth::SaveWorld(TodayName(SavePath), Eco, Folk, &Space);
			if (!FirstOutput.empty()) WriteHistory(FolderOf(FirstOutput) + "history_today.txt", Eco, Folk);
			std::printf("  Today: the world has reached the present. A copy of every output is kept, named ..._today\n");
			if (TotalYears > Y) std::printf("  The run carries on into the future\n");
		}
		for (; EventsShown < Eco.Events().size(); ++EventsShown)
		{
			std::printf("  Year %.0f: %s\n", Eco.Events()[EventsShown].Year, Eco.Events()[EventsShown].Text.c_str());
		}
		for (; FirstsShown < Folk.Firsts().size(); ++FirstsShown)
		{
			std::printf("  Year %.1f: %s\n", Folk.Firsts()[FirstsShown].Year, Folk.Firsts()[FirstsShown].Text.c_str());
		}
		ShowSpace();
		const bool Stopping = StopAsked || (!SavePath.empty() && FileExists(StopFile));
		if (Y > FirstYear && (Lived % SaveEvery == 0 || Y == TotalYears || Stopping))
		{
			Save(Y);
		}
		// From today on, people who die out stay gone, and a world with nothing alive ends.
		if (Eco.YearsAgo() < 0.0) Folk.StopNewBands();
		const bool AllDead = Eco.YearsAgo() < 0.0 && Eco.SpeciesAliveCount() == 0 && Folk.Alive() == 0 && Space.Count() == 0;
		if (Y == PlanetDies && Y == TotalYears && Space.Count() > 0 && Years > PlanetDies)
		{
			std::printf("Year %d (%s): the Sun has grown so bright that the oceans boil away. Life goes on beyond Earth: %.0f people in %d colonies.\n", Y,
				When(Eco.YearsAgo()).c_str(), Space.Alive(), Space.Count());
			Save(Y);
			Report(Y);
			AppendRunLog(RunLog, "Earth died at year " + std::to_string(Y) + "; the run goes on in the colonies beyond Earth");
			break;
		}
		if (AllDead || (Y == PlanetDies && Y == TotalYears))
		{
			std::printf(AllDead ? "Year %d (%s): the last species has died out. Nothing is left alive on Earth.\n"
			                    : "Year %d (%s): the Sun has grown so bright that the oceans boil away. The Earth can no longer hold life.\n",
				Y, When(Eco.YearsAgo()).c_str());
			Save(Y);
			Report(Y);
			AppendRunLog(RunLog, std::string("Ended      at year ") + std::to_string(Y) + (AllDead ? ": every species died out" : ": the planet died"));
			break;
		}
		std::fflush(stdout);
		if (Stopping)
		{
			std::remove(StopFile.c_str());
			std::printf("Stopped at year %d. Carry on later with --resume %s\n", Y, SavePath.c_str());
			Report(Y);
			AppendRunLog(RunLog, "Stopped    at year " + std::to_string(Y) + ", saved to " + SavePath);
			return 0;
		}
		++Lived;
		// Deep time: from 10,000 years ahead, each lived year stands for more planet years (1 more per
		// 10,000 years ahead), so a billion years takes days, not years.
		// While any state stands, every year is lived, so ice ages come at the pace people really meet them.
		// shortcut: skipped years are not lived (no growth, births or deaths), and past 20 million years ahead an
		// ice-age cycle passes in about 60 lived years; upgrade to a coarse long-step model if deep time matters.
		const int Skip = Folk.PolityCount() > 0 ? 0 : std::min({2000, static_cast<int>(-Eco.YearsAgo() / 10000.0), TotalYears - Y - 1});
		if (Skip > 0)
		{
			Eco.SkipYears(Skip);
			Y += Skip;
		}
	}

	// After Earth: only the colonies are left, so time moves in 100,000-year steps until the last one dies
	// or the red dwarfs they live by start to fade.
	if (Years > PlanetDies && Space.Count() > 0 && Eco.YearsAgo() <= 1.0 - earth::space::kEarthDies)
	{
		const double Start0 = Eco.YearsAgo() + Eco.Years();
		const double EndT = std::min(Years - Start0, earth::space::kLastStars);
		double T = std::max(Space.Time(), -Eco.YearsAgo());
		for (long long Step = 1; T < EndT; ++Step)
		{
			T = std::min(EndT, T + 1.0e5);
			Space.Advance(T, 0.0, {});
			ShowSpace();
			const bool Over = Space.Count() == 0;
			if (Step % 1000 == 0 || Over || T >= EndT)
				std::printf("Year %.0f (%s): Earth is lifeless; %.0f people in %d colonies beyond Earth\n", T + Start0, When(-T).c_str(), Space.Alive(),
					Space.Count());
			const bool Stopping = StopAsked || (!SavePath.empty() && FileExists(StopFile));
			if (Step % 10000 == 0 || Over || T >= EndT || Stopping) Save(TotalYears);
			if (Over)
			{
				// The run's end, worded so a watcher looking for "0 species" and "0 people in" sees it.
				std::printf("Year %.0f (%s): 0 species, 0 people in 0 colonies. The last colony beyond Earth has died out.\n", T + Start0, When(-T).c_str());
				AppendRunLog(RunLog, "Ended      at " + When(-T) + ": the last colony beyond Earth died out");
				break;
			}
			std::fflush(stdout);
			if (Stopping)
			{
				std::remove(StopFile.c_str());
				std::printf("Stopped at %s. Carry on later with --resume %s\n", When(-T).c_str(), SavePath.c_str());
				AppendRunLog(RunLog, "Stopped    at " + When(-T) + ", saved to " + SavePath);
				return 0;
			}
		}
		Report(TotalYears);
	}

	if (WithPeople)
	{
		const auto& Causes = Folk.DeathCauses();
		std::printf("People: %d alive in %d bands, generation %d, %lld born, %lld died (age %lld, predators %lld, hunger %lld, thirst %lld, injuries %lld), %lld animals hunted\n",
			Folk.Alive(), Folk.BandCount(), Folk.MaxGeneration(), Folk.TotalBirths(), Folk.TotalDeaths(), Causes[0], Causes[1], Causes[2],
			Causes[3], Causes[4], Folk.HuntsWon());
	}
	if (!BrainPath.empty() && Folk.Alive() > 0)
	{
		const earth::Npc& Oldest = SaveBrain(Folk, BrainPath);
		std::printf("Wrote the brain of NPC %u (age %.0f) to %s\n", Oldest.Id, Oldest.AgeYears(), BrainPath.c_str());
	}

	const double Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count();
	std::printf("\nFinal populations after %d years:\n", TotalYears);
	for (size_t s = 0; s < Species.size(); ++s)
	{
		std::printf("  %-26s %10.0f\n", Species[s].Name.c_str(), Eco.CountOf(static_cast<int>(s)));
	}
	std::printf("Simulated %d years in %.1f seconds.\n", TotalYears, Seconds);
	AppendRunLog(RunLog, "Finished   at year " + std::to_string(TotalYears) + " after " + std::to_string(static_cast<long long>(Seconds)) + " seconds");
	return 0;
}

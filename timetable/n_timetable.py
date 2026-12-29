import csv
from pathlib import Path

ROWS = [
    ("profile_1", "2027S", "Monday", 1, "09:00", "10:00", 60, "ECE295H1 S", "LEC", "0101", "In Person", "MC 102", false, ""),
    ("profile_1", "2027S", "Monday", 1, "10:00", "11:00", 60, "ECE243H1 S", "LEC", "0101", "In Person", "BA 1180", false, ""),
    ("profile_1", "2027S", "Monday", 1, "13:00", "15:00", 120, "ECE295H1 S", "TUT", "0101", "In Person", "BA 3128 / BA 2155", false, ""),
    ("profile_1", "2027S", "Monday", 1, "15:00", "17:00", 120, "ECE216H1 S", "PRA", "0101", "In Person", "SF 1012", true, "Alternating Weeks"),
    ("profile_1", "2027S", "Tuesday", 2, "09:00", "12:00", 180, "ECE243H1 S", "PRA", "0101", "In Person", "BA 3145 / BA 3155 / BA 3165", false, ""),
    ("profile_1", "2027S", "Tuesday", 2, "13:00", "14:00", 60, "ECE212H1 S", "LEC", "0101", "In Person", "BA 1180", false, ""),
    ("profile_1", "2027S", "Tuesday", 2, "14:00", "15:00", 60, "ECE221H1 S", "LEC", "0101", "In Person", "SF 1101", false, ""),
    ("profile_1", "2027S", "Tuesday", 2, "15:00", "17:00", 120, "ECE212H1 S", "TUT", "0101", "In Person", "BA 1210", false, ""),
    ("profile_1", "2027S", "Tuesday", 2, "17:00", "18:00", 60, "ECE216H1 S", "LEC", "0101", "In Person", "SF 1101", false, ""),
    ("profile_1", "2027S", "Wednesday", 3, "09:00", "12:00", 180, "ECE212H1 S", "PRA", "0101", "In Person", "GB 341", true, "Alternating Weeks"),
    ("profile_1", "2027S", "Wednesday", 3, "13:00", "14:00", 60, "ECE212H1 S", "LEC", "0101", "In Person", "BA 1160", false, ""),
    ("profile_1", "2027S", "Wednesday", 3, "14:00", "15:00", 60, "ECE221H1 S", "LEC", "0101", "In Person", "SF 1101", false, ""),
    ("profile_1", "2027S", "Wednesday", 3, "15:00", "17:00", 120, "ECE295H1 S", "PRA", "0101", "In Person", "SF 2206 / MY 435", false, ""),
    ("profile_1", "2027S", "Thursday", 4, "10:00", "11:00", 60, "ECE295H1 S", "LEC", "0101", "In Person", "BA 1160", false, ""),
    ("profile_1", "2027S", "Thursday", 4, "11:00", "12:00", 60, "ECE243H1 S", "LEC", "0101", "In Person", "MC 252", false, ""),
    ("profile_1", "2027S", "Thursday", 4, "13:00", "15:00", 120, "ECE221H1 S", "PRA", "0101", "In Person", "SF 2102 / SF 2206", true, "Alternating Weeks"),
    ("profile_1", "2027S", "Thursday", 4, "15:00", "17:00", 120, "ECE216H1 S", "TUT", "0101", "In Person", "GB 304", false, ""),
    ("profile_1", "2027S", "Thursday", 4, "17:00", "18:00", 60, "ECE216H1 S", "LEC", "0101", "In Person", "SF 1101", false, ""),
    ("profile_1", "2027S", "Friday", 5, "09:00", "11:00", 120, "ECE221H1 S", "TUT", "0101", "In Person", "MY 380", false, ""),
    ("profile_1", "2027S", "Friday", 5, "11:00", "12:00", 60, "ECE243H1 S", "LEC", "0101", "In Person", "BA 1180", false, ""),
    ("profile_1", "2027S", "Friday", 5, "13:00", "14:00", 60, "ECE212H1 S", "LEC", "0101", "In Person", "BA 1180", false, ""),
    ("profile_1", "2027S", "Friday", 5, "14:00", "15:00", 60, "ECE221H1 S", "LEC", "0101", "In Person", "BA 1170", false, ""),
    ("profile_1", "2027S", "Friday", 5, "17:00", "18:00", 60, "ECE216H1 S", "LEC", "0101", "In Person", "SF 1101", false, ""),
]

FIELDNAMES = [
    "profile", "term", "day", "day_order", "start_24h", "end_24h",
    "duration_min", "course_code", "section_type", "section_code",
    "delivery", "location", "alternating_weeks", "notes",
]

def main() -> None:
    out_dir = Path(__file__).resolve().parent
    out_path = out_dir / "n_timetable.csv"
    with out_path.open("w", newline="", encoding="utf-8") as f:
        writer = csv.writer(f)
        writer.writerow(FIELDNAMES)
        writer.writerows(ROWS)
    print(f"Wrote {len(ROWS)} rows to {out_path}")

if __name__ == "__main__":
    main()

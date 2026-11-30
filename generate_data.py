"""Generate data.csv: 50,000 synthetic transactions for the ingestion benchmark."""
import csv
import random
from datetime import datetime, timedelta

random.seed(42)  # same data on every run, so benchmarks are comparable

print("Generating 50,000 rows of dummy data...")

with open("data.csv", "w", newline="") as file:
    writer = csv.writer(file)
    writer.writerow(["id", "name", "transaction_amount", "timestamp"])

    base_time = datetime(2026, 1, 1)
    for i in range(1, 50001):
        name = f"user_{random.randint(1, 1000)}"
        amount = round(random.uniform(10.0, 5000.0), 2)
        timestamp = (base_time + timedelta(seconds=i)).strftime("%Y-%m-%dT%H:%M:%SZ")
        writer.writerow([i, name, amount, timestamp])

print("Done! data.csv is ready.")

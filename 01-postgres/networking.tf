# ===============================================================================
# FILE: networking.tf
# ===============================================================================
# One VPC, one subnet, and two firewall rules (HTTP for pgweb, SSH for admin).
# PostgreSQL listens on localhost only: there is no 5432 rule.
#
# Names start with "duckdb-" so this lab can share a project with gcp-postgres.
#
# NOTES:
#   - 0.0.0.0/0 source ranges are lab-only; restrict them for anything real
# ===============================================================================


# ===============================================================================
# VPC AND SUBNET
# ===============================================================================
resource "google_compute_network" "duckdb_vpc" {
  name                    = "duckdb-vpc"
  auto_create_subnetworks = false # explicit subnet below
}

resource "google_compute_subnetwork" "duckdb_subnet" {
  name          = "duckdb-subnet"
  ip_cidr_range = "10.0.0.0/24"
  region        = "us-central1"
  network       = google_compute_network.duckdb_vpc.id
}


# ===============================================================================
# FIREWALL: HTTP (pgweb on port 80)
# ===============================================================================
resource "google_compute_firewall" "allow_http" {
  name    = "duckdb-allow-http"
  network = google_compute_network.duckdb_vpc.id

  allow {
    protocol = "tcp"
    ports    = ["80"]
  }

  source_ranges = ["0.0.0.0/0"]
  target_tags   = ["duckdb-allow-http"]
}


# ===============================================================================
# FIREWALL: SSH (gcloud compute ssh)
# ===============================================================================
resource "google_compute_firewall" "allow_ssh" {
  name    = "duckdb-allow-ssh"
  network = google_compute_network.duckdb_vpc.id

  allow {
    protocol = "tcp"
    ports    = ["22"]
  }

  source_ranges = ["0.0.0.0/0"]
  target_tags   = ["duckdb-allow-ssh"]
}

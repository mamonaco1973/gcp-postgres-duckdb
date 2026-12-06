# ===============================================================================
# FILE: vm.tf
# ===============================================================================
# The whole lab is one Ubuntu 26.04 VM: PostgreSQL 18 with sas_fdw and
# pg_duckdb, the sample files in /data, and pgweb on port 80.
#
# PostgreSQL runs on the VM, not Cloud SQL: Cloud SQL can't load custom C
# extensions, and both sas_fdw and pg_duckdb are C extensions.
#
# The startup script clones the public repo and runs
# 01-postgres/scripts/setup_server.sh from it, so changes must be pushed
# before an apply picks them up.
# ===============================================================================


# ===============================================================================
# COMPUTE INSTANCE
# ===============================================================================
# e2-standard-4: building ReadStat and sas_fdw, DuckDB's worker threads and
# the 6M-row benchmark all benefit from 4 vCPUs and 16 GB.
# ===============================================================================
resource "google_compute_instance" "duckdb_vm" {
  name         = "duckdb-vm"
  machine_type = "e2-standard-4"
  zone         = "us-central1-a"

  # -----------------------------------------------------------------------------
  # Boot disk: 50 GB for the benchmark files (SAS ~1 GB, CSV ~0.8 GB) and the
  # native copy of lineitem (~1 GB)
  # -----------------------------------------------------------------------------
  boot_disk {
    initialize_params {
      image = data.google_compute_image.ubuntu_latest.self_link
      size  = 50
      type  = "pd-balanced"
    }
  }

  network_interface {
    network    = google_compute_network.duckdb_vpc.id
    subnetwork = google_compute_subnetwork.duckdb_subnet.id
    access_config {} # public IP for pgweb and SSH
  }

  metadata_startup_script = templatefile("./scripts/startup.sh.template", {
    POSTGRES_PASSWORD = random_password.postgres.result
    REPO_URL          = "https://github.com/mamonaco1973/gcp-postgres-duckdb.git"
  })

  tags = [
    "duckdb-allow-ssh",
    "duckdb-allow-http"
  ]

  service_account {
    email  = local.credentials.client_email
    scopes = ["cloud-platform"]
  }
}


# ===============================================================================
# DATA SOURCE: UBUNTU 26.04 LTS IMAGE
# ===============================================================================
data "google_compute_image" "ubuntu_latest" {
  family  = "ubuntu-2604-lts-amd64"
  project = "ubuntu-os-cloud"
}


# ===============================================================================
# OUTPUTS
# ===============================================================================
output "pgweb_url" {
  value = "http://${google_compute_instance.duckdb_vm.network_interface[0].access_config[0].nat_ip}/"
}

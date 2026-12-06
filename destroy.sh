#!/bin/bash
# ===============================================================================
# FILE: destroy.sh
# ===============================================================================
# Tears down the lab: the VM, its network, firewall rules and secret.
#
# This script:
#   1) Validates the local environment and required tooling
#   2) Destroys all Terraform-managed infrastructure
#
# FAST-FAIL BEHAVIOR:
#   - Script exits immediately on any error
#   - Prevents partial or inconsistent teardown
#
# WARNING:
#   - This operation is destructive and irreversible
#   - The VM and everything on it (database, generated benchmark files) is
#     deleted
# ===============================================================================

# Enable strict shell behavior:
#   -e  Exit immediately if a command exits non-zero
#   -u  Treat unset variables as an error
#   -o pipefail  Fail pipelines if any command fails
set -euo pipefail


# ===============================================================================
# VALIDATE ENVIRONMENT
# ===============================================================================
# - Ensures required commands, credentials, and permissions are present
# - check_env.sh is responsible for printing actionable errors
# ===============================================================================
./check_env.sh


# ===============================================================================
# DESTROY TERRAFORM MANAGED INFRASTRUCTURE
# ===============================================================================
# - Destroys the VM, networking, firewall rules and the secret
# - Runs non-interactively for automation and repeatability
# ===============================================================================
cd 01-postgres
terraform init
terraform destroy -auto-approve
cd ..

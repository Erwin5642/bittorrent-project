#!/usr/bin/env bash
# Deploys the rendezvous server to AWS (EC2 + Elastic IP, image in ECR).
#
# usage: rendezvous/deploy.sh <command>
#   up        creates the ECR repository, pushes the image and creates/updates the stack
#   update    pushes a new image and restarts the container (without recreating the instance)
#   status    shows the address and tests the server with PING
#   logs      latest log lines (CloudWatch)
#   destroy   removes the stack (use --purge to also delete the ECR repository)
#
# Requires: aws cli v2 (already authenticated), docker, bash. Optional variables:
#   AWS_REGION (default: the one from `aws configure`, else us-east-1), STACK (bt-rendezvous),
#   PORT (7000), TTL (60), ALLOWED_CIDR (0.0.0.0/0), INSTANCE_TYPE (t3.micro)
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
STACK="${STACK:-bt-rendezvous}"
REPO="${REPO:-bt-rendezvous}"
export AWS_REGION="${AWS_REGION:-$(aws configure get region 2>/dev/null || true)}"
export AWS_REGION="${AWS_REGION:-us-east-1}"
export AWS_DEFAULT_REGION="$AWS_REGION"

need() { command -v "$1" >/dev/null || { echo "error: missing command $1" >&2; exit 1; }; }
out() { aws cloudformation describe-stacks --stack-name "$STACK" --query "Stacks[0].Outputs[?OutputKey=='$1'].OutputValue" --output text; }

account() { aws sts get-caller-identity --query Account --output text; }
registry() { echo "$(account).dkr.ecr.$AWS_REGION.amazonaws.com"; }
image() { echo "$(registry)/$REPO:latest"; }

push_image() {
    need docker
    aws ecr describe-repositories --repository-names "$REPO" >/dev/null 2>&1 ||
        aws ecr create-repository --repository-name "$REPO" --image-scanning-configuration scanOnPush=true >/dev/null
    aws ecr get-login-password | docker login --username AWS --password-stdin "$(registry)"
    # The instance is x86_64 (t3); force the architecture even when building on an M1 Mac.
    docker build --platform linux/amd64 -t "$(image)" "$HERE"
    docker push "$(image)"
}

case "${1:-}" in
up)
    need aws
    push_image
    aws cloudformation deploy --stack-name "$STACK" --template-file "$HERE/aws-template.yaml" \
        --capabilities CAPABILITY_IAM --no-fail-on-empty-changeset \
        --parameter-overrides "ImageUri=$(image)" "Port=${PORT:-7000}" "TtlSeconds=${TTL:-60}" \
        "AllowedCidr=${ALLOWED_CIDR:-0.0.0.0/0}" "InstanceType=${INSTANCE_TYPE:-t3.micro}"
    echo
    echo "Rendezvous server: $(out Address)"
    echo "Paste this address into the app's Settings tab."
    ;;
update)
    need aws
    push_image
    id="$(out InstanceId)"
    cmd="$(aws ssm send-command --instance-ids "$id" --document-name AWS-RunShellScript \
        --parameters "commands=[\"/usr/local/bin/rdv-update.sh $(image)\"]" \
        --query Command.CommandId --output text)"
    aws ssm wait command-executed --command-id "$cmd" --instance-id "$id"
    echo "container restarted with the new image"
    ;;
status)
    need aws
    addr="$(out Address)"
    echo "address: $addr"
    bash "$HERE/rdv.sh" "$addr" ping
    ;;
logs)
    need aws
    aws logs tail "$(out LogGroup)" --since "${SINCE:-30m}"
    ;;
destroy)
    need aws
    aws cloudformation delete-stack --stack-name "$STACK"
    aws cloudformation wait stack-delete-complete --stack-name "$STACK"
    if [[ "${2:-}" == "--purge" ]]; then
        aws ecr delete-repository --repository-name "$REPO" --force >/dev/null
    fi
    echo "removed"
    ;;
*)
    sed -n '2,15p' "$0" >&2
    exit 2
    ;;
esac

# All clients in the cluster at once: each uploads its own file
# and then downloads the next client's. Measures how many finish and how long it takes.
#   WAVE=<n>   how many clients act at a time (default 10)

WAVE="${WAVE:-10}"
TOTAL=${#CLIENT_LIST[@]}

phase "Setup"
cl fixtures >/dev/null || die "fixtures failed"
phase_done

phase "Boot: $TOTAL clients and ${#NODE_LIST[@]} Super Peers"
boot_cluster
clients_start || die "clients did not start"
# one unique file per client, created on its machine
for h in "${HOST_LIST[@]}"; do
    abs="$(host_abs "$h")"
    script=""
    while read -r c; do
        script+="{ cat '$abs/run/files/document_a.pdf'; echo '$c'; } > '$abs/run/files/load_$c.pdf'; "
    done < <(clients_on_host "$h")
    rexec_t 60 "$h" "$script" || die "could not create the load files on $h"
done
phase_done

run_wave() {
    local verb="$1" i end c n ok=0 bad=0
    local -A seq=()
    for ((i = 0; i < TOTAL; i += WAVE)); do
        end=$((i + WAVE))
        ((end > TOTAL)) && end=$TOTAL
        for ((j = i; j < end; j++)); do
            c="${CLIENT_LIST[$j]}"
            case "$verb" in
            upload) echo "$c upload $(client_file "$c" "load_$c.pdf")" ;;
            download)
                nxt="${CLIENT_LIST[$(((j + 1) % TOTAL))]}"
                echo "$c download load_$nxt.pdf $(client_out "$c" "load.out")"
                ;;
            esac
        done | client_send_many
        for ((j = i; j < end; j++)); do
            c="${CLIENT_LIST[$j]}"
            n="$(client_sent "$c")"
            if client_wait "$c" "$n" 180; then ok=$((ok + 1)); else bad=$((bad + 1)); say "failed: $c ($verb)"; fi
        done
    done
    RUN_OK=$ok
    RUN_BAD=$bad
}

phase "Simultaneous upload: $TOTAL clients, $WAVE at a time"
T0=$(now_ms)
run_wave upload
metric "uploads completed ($TOTAL clients)" "$RUN_OK ok, $RUN_BAD failures in $(fmt_s $(($(now_ms) - T0)))" "all"
((RUN_BAD == 0)) || die "$RUN_BAD upload(s) failed"
phase_done "$RUN_OK uploads"

phase "Simultaneous download: each client downloads the next one's file"
T0=$(now_ms)
run_wave download
metric "downloads completed ($TOTAL clients)" "$RUN_OK ok, $RUN_BAD failures in $(fmt_s $(($(now_ms) - T0)))" "all"
((RUN_BAD == 0)) || die "$RUN_BAD download(s) failed"
phase_done "$RUN_OK downloads with SHA-256 verified"

phase "Consistency: same LogIndex on all Super Peers"
mirror_sync "${NODE_LIST[@]}" || die "log mirror lagging"
for n in "${NODE_LIST[@]}"; do
    cl_assert_state "$n" "$TOTAL" "$TOTAL" "load_${CLIENT_LIST[0]}.pdf"
done
phase_done

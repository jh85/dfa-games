cmp_hashes () 
{ 
    local n_ref n_new n_diff;
    n_ref=$(grep -v wdl-tablebase "$1" | wc -l);
    n_new=$(wc -l < "$2");
    n_diff=$(diff <(grep -v wdl-tablebase "$1") "$2" | grep -c '^[<>]');
    if [ "$n_new" -gt 0 ] && [ "$n_ref" = "$n_new" ] && [ "$n_diff" = 0 ]; then
        echo "PASS $3: $n_new named DFAs identical to reference";
    else
        echo "FAIL $3: ref=$n_ref new=$n_new differing_lines=$n_diff";
    fi
}
cmp_hashes "$@"

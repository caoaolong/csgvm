class CallIfaceStatic implements AIBadApi {
    String f() {
        return AIBadApi.super.code();
    }
}

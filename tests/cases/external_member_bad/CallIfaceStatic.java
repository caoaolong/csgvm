class CallIfaceStatic implements AIBadApi {
    public String missing() {
        return "ok";
    }

    String f() {
        return AIBadApi.super.code();
    }
}

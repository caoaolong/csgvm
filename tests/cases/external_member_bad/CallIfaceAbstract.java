class CallIfaceAbstract implements AIBadApi {
    public String missing() {
        return "ok";
    }

    String f() {
        return AIBadApi.super.missing();
    }
}
